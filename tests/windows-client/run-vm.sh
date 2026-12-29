#!/usr/bin/env bash
set -euo pipefail

# Only a manually authorized, disposable hosted runner may install the
# evaluation guest. Never attach a host disk or a network interface.
[[ ${GITHUB_ACTIONS:-} == true && ${RUNNER_ENVIRONMENT:-} == github-hosted &&
   ${RUNNER_OS:-} == Linux && ${WSNIP_ACCEPT_EVALUATION:-} == true ]] || exit 2
case ${WSNIP_GUEST_DPI:-} in 96|144|192) ;; *) exit 2 ;; esac
umask 077

fixture_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
payload_dir=$(realpath -- "$1")
report_dir=$(realpath -m -- "$2")
vm_dir=$(mktemp -d "${RUNNER_TEMP:-/tmp}/wsnip-client.XXXXXX")
mkdir -p "$report_dir" "$vm_dir/answer/wsnip-client" "$vm_dir/tpm"

test -c /dev/kvm || { echo 'This test needs the hosted x64 runner to expose KVM'; exit 1; }
df -h "$vm_dir"
sudo apt-get update -qq
sudo apt-get install -qq --no-install-recommends qemu-system-x86 qemu-utils ovmf swtpm xorriso acl
sudo setfacl -m "u:$(id -un):rw" /dev/kvm

# English Windows 11 Enterprise Evaluation, from Microsoft's Evaluation Center.
iso_link='https://go.microsoft.com/fwlink/?LinkId=2382600&clcid=0x409&culture=en-us&country=us'
curl --fail --silent --show-error --location --retry 2 --max-time 780 \
    --proto '=https' --proto-redir '=https' "$iso_link" -o "$vm_dir/windows.iso"
sha256sum "$vm_dir/windows.iso" | cut -d ' ' -f 1 > "$report_dir/evaluation-iso.sha256"
cp -a "$payload_dir/." "$vm_dir/answer/wsnip-client"
cp -- "$fixture_dir/start-guest.cmd" "$fixture_dir/run-guest.ps1" "$vm_dir/answer/wsnip-client"
touch "$vm_dir/answer/wsnip-client/boot-baseline"
printf '%s\n' "$WSNIP_GUEST_DPI" > "$vm_dir/answer/wsnip-client/target-dpi.txt"
password="Qa7-$(openssl rand -hex 12)"
sed -e "s/GUEST_PASSWORD/$password/g" -e "s/GUEST_DPI/$WSNIP_GUEST_DPI/g" "$fixture_dir/unattend.xml" > "$vm_dir/answer/autounattend.xml"
xorriso -as mkisofs -quiet -iso-level 3 -J -r -V WSNIP_QA -o "$vm_dir/answer.iso" "$vm_dir/answer"
qemu-img create -q -f qcow2 "$vm_dir/client.qcow2" 72G
cp /usr/share/OVMF/OVMF_VARS_4M.ms.fd "$vm_dir/vars.fd"
swtpm socket --tpm2 --tpmstate "dir=$vm_dir/tpm" --ctrl "type=unixio,path=$vm_dir/tpm.sock" --daemon

qemu_pid=''
serial_pid=''
cleanup() {
    if [[ -n "$serial_pid" ]]; then kill "$serial_pid" 2>/dev/null || true; fi
    if [[ -n "$qemu_pid" ]]; then kill "$qemu_pid" 2>/dev/null || true; wait "$qemu_pid" 2>/dev/null || true; fi
    rm -f -- "$vm_dir/windows.iso" "$vm_dir/answer/autounattend.xml" "$vm_dir/answer.iso" "$vm_dir/client.qcow2"
}
trap cleanup EXIT
: > "$report_dir/serial.log"
# Use guest-aware timers for the CPU-only desktop, with the same timeouts
# as the previous run. https://www.qemu.org/docs/master/system/i386/hyperv.html
guest_cpu=host,hv-time=on,hv-runtime=on,hv-vapic=on,hv-spinlocks=0x1fff,hv-vpindex=on,hv-synic=on,hv-stimer=on
# Request a full HD display if standard VGA exposes EDID preferences.
display=(-vga std)
if qemu-system-x86_64 -device VGA,help 2>&1 | grep -E 'xres=' >/dev/null; then
    display+=(-global VGA.xres=1920 -global VGA.yres=1080)
fi
qemu-system-x86_64 -machine q35,accel=kvm,smm=on -cpu "$guest_cpu" -smp 4,sockets=1,cores=4,threads=1 -m 7680 \
    -global driver=cfi.pflash01,property=secure,value=on \
    -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd \
    -drive "if=pflash,format=raw,file=$vm_dir/vars.fd" \
    -drive "if=none,id=system,format=qcow2,file=$vm_dir/client.qcow2" -device ide-hd,drive=system,bus=ide.0,bootindex=1 \
    -drive "if=none,id=installer,format=raw,readonly=on,media=cdrom,file=$vm_dir/windows.iso" -device ide-cd,drive=installer,bus=ide.1,bootindex=2 \
    -drive "if=none,id=answer,format=raw,readonly=on,media=cdrom,file=$vm_dir/answer.iso" -device ide-cd,drive=answer,bus=ide.2 \
    -chardev "socket,id=chrtpm,path=$vm_dir/tpm.sock" -tpmdev emulator,id=tpm0,chardev=chrtpm -device tpm-tis,tpmdev=tpm0 \
    "${display[@]}" -display none -nic none -monitor none -qmp "unix:$vm_dir/monitor.sock,server=on,wait=off" \
    -serial "file:$report_dir/serial.log" > "$report_dir/qemu.log" 2>&1 &
qemu_pid=$!

vm_command() {
    python3 - "$vm_dir/monitor.sock" "$1" <<'PY'
import json
import socket
import sys
with socket.socket(socket.AF_UNIX) as connection:
    connection.settimeout(5)
    connection.connect(sys.argv[1])
    with connection.makefile('rwb') as stream:
        stream.readline()
        def send(command, **arguments):
            stream.write(json.dumps({'execute': command, 'arguments': arguments}).encode() + b'\n')
            stream.flush()
            while line := stream.readline():
                reply = json.loads(line)
                if 'error' in reply:
                    raise RuntimeError(reply['error'])
                if 'return' in reply:
                    return reply['return']
            raise RuntimeError('QMP disconnected')
        send('qmp_capabilities')
        result = send('human-monitor-command', **{'command-line': sys.argv[2]})
        if result:
            print(result)
PY
}

for ((i=0; i < 20; ++i)); do
    if [[ -S "$vm_dir/monitor.sock" ]]; then break; fi
    kill -0 "$qemu_pid" || { cat "$report_dir/qemu.log"; exit 1; }
    sleep 1
done
guest_reboot_case() {
    awk '
        /^Begin / {
            name = substr($0, 7)
            sub(/\r$/, "", name)
        }
        name != "" && /BdsDxe: (loading|starting) Boot[[:xdigit:]]+/ {
            print name
            exit
        }
    ' "$report_dir/serial.log"
}

# The setup DVD briefly asks for a key. The installed disk boots first after setup.
for ((i=0; i < 12; ++i)); do
    vm_command 'sendkey ret'
    sleep 1
done
tail -n +1 -f "$report_dir/serial.log" &
serial_pid=$!
ctrl_sent=false
for ((i=0; i < 720; ++i)); do
    if [[ $ctrl_sent == false ]] && grep -aq '^WSNIP_TEST_CTRL_PAIR$' "$report_dir/serial.log"; then
        # The app ignores SendInput for double taps. Feed only this fixed
        # pair to the disposable guest's virtual keyboard, once per boot.
        ctrl_sent=true
        vm_command 'sendkey ctrl 60'
        sleep 0.17
        vm_command 'sendkey ctrl 60'
    fi
    if grep -q '^WSNIP_CLIENT_RESULT=' "$report_dir/serial.log"; then
        grep -q '^WSNIP_CLIENT_RESULT=0' "$report_dir/serial.log"
        exit
    fi
    if grep -aq 'BdsDxe: No bootable option or device was found' "$report_dir/serial.log"; then
        echo 'UEFI found no bootable device. Windows setup did not launch the test harness.'
        exit 1
    fi
    reboot_case=$(guest_reboot_case)
    if [[ -n "$reboot_case" ]]; then
        echo "The Windows 11 guest restarted after starting $reboot_case"
        exit 1
    fi
    if ! kill -0 "$qemu_pid"; then cat "$report_dir/qemu.log"; exit 1; fi
    if ((i % 12 == 0)); then
        # The harness writes a heartbeat every ten seconds while a case runs.
        if grep -aq '^Begin WSnip' "$report_dir/serial.log" &&
            (( $(date +%s) - $(stat -c%Y "$report_dir/serial.log") > 180 )); then
            echo 'No guest heartbeat for three minutes.'
            vm_command 'info status' || echo 'Could not query the VM state.'
            exit 1
        fi
    fi
    sleep 5
done
echo 'The Windows desktop suite did not report a result before timeout'
exit 1
