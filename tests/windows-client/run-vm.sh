#!/usr/bin/env bash
set -euo pipefail

fixture_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
payload_dir=$(realpath -- "$1")
report_dir=$(realpath -m -- "$2")
vm_dir=$(mktemp -d "${RUNNER_TEMP:-/tmp}/wsnip-client.XXXXXX")
mkdir -p "$report_dir" "$vm_dir/answer/wsnip-client" "$vm_dir/tpm"

test -c /dev/kvm || { echo 'This test needs the hosted x64 runner to expose KVM'; exit 1; }
df -h "$vm_dir"
sudo apt-get update -qq
sudo apt-get install -qq --no-install-recommends qemu-system-x86 qemu-system-gui qemu-utils ovmf swtpm xorriso acl pulseaudio pulseaudio-utils
sudo setfacl -m "u:$(id -un):rw" /dev/kvm

# English Windows 11 Enterprise Evaluation, from Microsoft's Evaluation Center.
iso_link='https://go.microsoft.com/fwlink/?LinkId=2382600&clcid=0x409&culture=en-us&country=us'
curl --fail --silent --show-error --location --retry 2 --max-time 780 \
    --proto '=https' --proto-redir '=https' "$iso_link" -o "$vm_dir/windows.iso"
sha256sum "$vm_dir/windows.iso" | cut -d ' ' -f 1 > "$report_dir/evaluation-iso.sha256"
cp -a "$payload_dir/." "$vm_dir/answer/wsnip-client"
cp -- "$fixture_dir/start-guest.cmd" "$fixture_dir/run-guest.ps1" "$vm_dir/answer/wsnip-client"
if [[ ${WSNIP_BOOT_BASELINE:-false} == true ]]; then
    touch "$vm_dir/answer/wsnip-client/boot-baseline"
fi
password="Qa7-$(openssl rand -hex 12)"
sed "s/GUEST_PASSWORD/$password/g" "$fixture_dir/unattend.xml" > "$vm_dir/answer/autounattend.xml"
xorriso -as mkisofs -quiet -iso-level 3 -J -r -V WSNIP_QA -o "$vm_dir/answer.iso" "$vm_dir/answer"
qemu-img create -q -f qcow2 "$vm_dir/client.qcow2" 72G
cp /usr/share/OVMF/OVMF_VARS_4M.ms.fd "$vm_dir/vars.fd"
swtpm socket --tpm2 --tpmstate "dir=$vm_dir/tpm" --ctrl "type=unixio,path=$vm_dir/tpm.sock" --daemon

qemu_pid=''
serial_pid=''
cleanup() {
    if [[ -n "$serial_pid" ]]; then kill "$serial_pid" 2>/dev/null || true; fi
    if [[ -n "$qemu_pid" ]]; then kill "$qemu_pid" 2>/dev/null || true; wait "$qemu_pid" 2>/dev/null || true; fi
    if [[ -n ${PULSE_RUNTIME_PATH:-} && "$PULSE_RUNTIME_PATH" == "$vm_dir/audio" ]]; then pactl -s "unix:$vm_dir/audio/native" exit || true; fi
}
trap cleanup EXIT
: > "$report_dir/serial.log"
# Use guest-aware timers for the CPU-only desktop, with the same timeouts
# as the previous run. https://www.qemu.org/docs/master/system/i386/hyperv.html
# This PulseAudio process has no device discovery, real input or speakers.
# The guest mic receives a generated 1450 Hz sine. Guest playback is dropped.
export PULSE_RUNTIME_PATH="$vm_dir/audio"
mkdir -m 700 "$PULSE_RUNTIME_PATH"
unset PULSE_SERVER
cat >"$vm_dir/fixture.pa" <<'PULSE'
load-module module-native-protocol-unix
load-module module-null-sink sink_name=discard rate=48000 channels=2
load-module module-null-sink sink_name=tone rate=48000 channels=2
load-module module-sine sink=tone frequency=1450
set-default-sink discard
set-default-source tone.monitor
PULSE
pulseaudio -n --daemonize=yes --exit-idle-time=-1 --log-target="file:$vm_dir/synth.log" -F "$vm_dir/fixture.pa" || {
    cat "$vm_dir/synth.log"; exit 1; }
export PULSE_SERVER="unix:$PULSE_RUNTIME_PATH/native"
pactl list short sources
pactl list short sinks
pactl list short sources | awk '$2=="tone.monitor" {hit=1} END {exit !hit}'
pactl list short sinks | grep -w 'discard' > /dev/null
# Validate only the explicitly named, generated signal on this private
# server. Never use a hardware endpoint or store a PCM file.
timeout 20s python3 - <<'VERIFY'
import array,math,os,subprocess,time
assert os.environ['PULSE_SERVER']=='unix:'+os.environ['PULSE_RUNTIME_PATH']+'/native'
command=['parec','--device=tone.monitor','--raw','--format=s16le','--rate=48000','--channels=1','--latency-msec=20']
process=subprocess.Popen(command,stdout=subprocess.PIPE)
try:
    process.stdout.read(48000)
    begin=time.monotonic()
    signal=array.array('h',process.stdout.read(96000))
    elapsed=time.monotonic()-begin
    assert len(signal)==48000
    def level(freq):
        def energy(k):
            return abs(sum(complex(math.cos(j*k),math.sin(j*k))*sample for j,sample in enumerate(signal)))*2/len(signal)
        return energy(2*math.pi*freq/48000)
    source,noise=level(1450),level(2050)
    print('Generated monitor frames=%d elapsed=%.3f tone1450=%.1f noise2050=%.1f' %(len(signal),elapsed,source,noise))
    assert source>max(60,4*noise)
finally:
    process.terminate()
    process.wait(timeout=10)
VERIFY
audio=(-audiodev "pa,id=fixture,server=$PULSE_SERVER,in.name=tone.monitor,out.name=discard,in.frequency=48000,out.frequency=48000,timer-period=2500,in.latency=20000,out.latency=20000"
       -device ich9-intel-hda -device hda-duplex,audiodev=fixture)
guest_cpu=host,hv-time=on,hv-runtime=on,hv-vapic=on,hv-spinlocks=0x1fff,hv-vpindex=on,hv-synic=on,hv-stimer=on
qemu-system-x86_64 -machine q35,accel=kvm,smm=on -cpu "$guest_cpu" -smp 4,sockets=1,cores=4,threads=1 -m 7680 \
    -global driver=cfi.pflash01,property=secure,value=on \
    -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd \
    -drive "if=pflash,format=raw,file=$vm_dir/vars.fd" \
    -drive "if=none,id=system,format=qcow2,file=$vm_dir/client.qcow2" -device ide-hd,drive=system,bus=ide.0,bootindex=1 \
    -drive "if=none,id=installer,format=raw,readonly=on,media=cdrom,file=$vm_dir/windows.iso" -device ide-cd,drive=installer,bus=ide.1,bootindex=2 \
    -drive "if=none,id=answer,format=raw,readonly=on,media=cdrom,file=$vm_dir/answer.iso" -device ide-cd,drive=answer,bus=ide.2 \
    -chardev "socket,id=chrtpm,path=$vm_dir/tpm.sock" -tpmdev emulator,id=tpm0,chardev=chrtpm -device tpm-tis,tpmdev=tpm0 \
    "${audio[@]}" -vga std -display none -nic none -monitor none -qmp "unix:$vm_dir/monitor.sock,server=on,wait=off" \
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
vm_command "screendump $report_dir/boot.ppm"
tail -n +1 -f "$report_dir/serial.log" &
serial_pid=$!
for ((i=0; i < 552; ++i)); do
    if grep -q '^WSNIP_CLIENT_RESULT=' "$report_dir/serial.log"; then
        vm_command "screendump $report_dir/desktop.ppm" || true
        grep -q '^WSNIP_CLIENT_RESULT=0' "$report_dir/serial.log"
        exit
    fi
    if grep -aq 'BdsDxe: No bootable option or device was found' "$report_dir/serial.log"; then
        echo 'UEFI found no bootable device. Windows setup did not launch the test harness.'
        exit 1
    fi
    reboot_case=$(guest_reboot_case)
    if [[ -n "$reboot_case" ]]; then
        vm_command "screendump $report_dir/desktop.ppm" || true
        echo "The Windows 11 guest restarted after starting $reboot_case"
        exit 1
    fi
    if ! kill -0 "$qemu_pid"; then cat "$report_dir/qemu.log"; exit 1; fi
    if ((i % 12 == 0)); then
        vm_command "screendump $report_dir/desktop.ppm" || true
        # The harness writes a heartbeat every five seconds while a case runs.
        if grep -aq '^Begin WSnip' "$report_dir/serial.log" &&
            (( $(date +%s) - $(stat -c%Y "$report_dir/serial.log") > 180 )); then
            echo 'No guest heartbeat for three minutes. Retaining the last desktop frame.'
            exit 1
        fi
    fi
    sleep 5
done
vm_command "screendump $report_dir/desktop.ppm" || true
echo 'The Windows desktop suite did not report a result before timeout'
exit 1
