// Isolated Windows 11 evaluation guest only. Its virtual mic is a private synthesized sine.
#include "win/recording_worker.hpp"
#include "win/audio_capture.hpp"
#include "win/clip_reader.hpp"
#include <mmsystem.h>
#include <dwmapi.h>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <numbers>
#include <thread>
#include <stdexcept>

using namespace wsnip;
using namespace wsnip::win;
namespace {
bool started, stopped;
HRESULT done;
void check(bool yes, const char* title) { if (!yes) throw std::runtime_error(title); }
void hr(HRESULT result, const char* title) {
    if (FAILED(result)) {
        std::printf("HRESULT %s=0x%08lx\n", title, static_cast<unsigned long>(result));
        throw std::runtime_error(title);
    }
}

LRESULT CALLBACK window_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg==recording_started) { started=true; return 0; }
    if(msg==recording_stopped) { stopped=true;done=static_cast<HRESULT>(wp); return 0; }
    return DefWindowProcW(window,msg,wp,lp);
}

void pump(int ms,bool opening=false,bool closing=false) {
    const auto end=GetTickCount64()+ms;
    while (GetTickCount64()<end) {
        MSG message{};
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&message);
        if ((opening&&started)||stopped)break;
        MsgWaitForMultipleObjects(0,nullptr,FALSE,12,QS_ALLINPUT);
    }
    if(stopped)hr(done,"capture worker");
    if(opening)check(started,"worker start timeout");
    if(closing)check(stopped,"worker finish timeout");
}
struct Speaker {
    WAVEHDR header{};
    HWAVEOUT output{};
    std::vector<int16_t> data;
    void play(){
        WAVEFORMATEX format{WAVE_FORMAT_PCM,2,48000,192000,4,16,0};
        check(waveOutOpen(&output,WAVE_MAPPER,&format,0,0,CALLBACK_NULL)==MMSYSERR_NOERROR,"open virtual render endpoint");
        data.resize(96000);
        for(int i=0;i<48000;++i)data[2*i]=data[2*i+1]=static_cast<int16_t>(7200*std::sin(i*2*std::numbers::pi*550/48000));
        header.lpData=reinterpret_cast<char*>(data.data());
        header.dwBufferLength=static_cast<DWORD>(data.size()*2);
        header.dwFlags=WHDR_BEGINLOOP|WHDR_ENDLOOP;
        header.dwLoops=300;
        check(waveOutPrepareHeader(output,&header,sizeof(header))==MMSYSERR_NOERROR,"prepare synthetic render stream");
        check(waveOutWrite(output,&header,sizeof(header))==MMSYSERR_NOERROR,"play synthetic render stream");
    }
    ~Speaker(){
        if(output){waveOutReset(output);waveOutUnprepareHeader(output,&header,sizeof(header));waveOutClose(output);}
    }
};

double amplitude(const std::vector<int16_t>& pcm, int frequency, bool second) {
    constexpr int n=960;
    const int count=static_cast<int>(pcm.size()/2);
    const int first=second? count*3/5:count/10;
    const int end=second?count*9/10:count*2/5;
    double total=0; int blocks=0;
    for(int block=first; block+n<=end;block+=n) {
        double real=0,imag=0;
        for(int j=0;j<n;++j) {
            const double rad=2*std::numbers::pi*frequency*j/48000;
            real+=std::cos(rad)*pcm[2*(block+j)];
            imag+=std::sin(rad)*pcm[2*(block+j)];
        }
        total+=2*std::hypot(real,imag)/n; ++blocks;
    }
    return blocks?total/blocks:0;
}
// This process is started only in the isolated VM with no hardware inputs.
// Compare the synthetic device against a separate WinMM client through
// the same normal runs. Never persist a reference buffer.
struct VirtualReference {
    HWAVEIN stream{};
    WAVEHDR header{};
    std::vector<int16_t> storage;
    DWORD from{};
    void start() {
        WAVEFORMATEX format{WAVE_FORMAT_PCM,2,48000,192000,4,16,0};
        storage.resize(48000 * 2 * 90);
        header.lpData=reinterpret_cast<char*>(storage.data());
        header.dwBufferLength=static_cast<DWORD>(storage.size()*2);
        check(waveInOpen(&stream,WAVE_MAPPER,&format,0,0,CALLBACK_NULL)==MMSYSERR_NOERROR,"synthetic reference open");
        check(waveInPrepareHeader(stream,&header,sizeof(header))==MMSYSERR_NOERROR,"synthetic reference prepare");
        check(waveInAddBuffer(stream,&header,sizeof(header))==MMSYSERR_NOERROR,"synthetic reference queue");
        check(waveInStart(stream)==MMSYSERR_NOERROR,"synthetic reference start");
    }
    DWORD position() {
        MMTIME t{}; t.wType=TIME_SAMPLES;
        check(waveInGetPosition(stream,&t,sizeof(t))==MMSYSERR_NOERROR&&t.wType==TIME_SAMPLES,"virtual sample position");
        return t.u.sample;
    }
    struct Part { DWORD begin,end; };
    std::vector<Part> ranges;
    void mark(bool end) {
        if (!stream) return;
        if (!end) from=position(); else ranges.push_back({from,position()});
    }
    void stop() {
        if (!stream) return;
        check(waveInReset(stream)==MMSYSERR_NOERROR,"stop virtual comparison");
        const DWORD frames=header.dwBytesRecorded/4;
        check(waveInUnprepareHeader(stream,&header,sizeof(header))==MMSYSERR_NOERROR,"unprepare virtual comparison");
        waveInClose(stream);stream=nullptr;
        int n=0;
        for (const auto& range:ranges) {
            check(range.end<=frames&&range.end>range.begin,"comparison samples present");
            const std::vector<int16_t> part(storage.begin()+range.begin*2,storage.begin()+range.end*2);
            std::printf("Independent %d frames=%zu tone1450=%.2f noise2050=%.2f second1450=%.2f zeros=%d\n",
                ++n,part.size()/2,amplitude(part,1450,false),amplitude(part,2050,false),amplitude(part,1450,true),
                static_cast<int>(std::count(part.begin(),part.end(),int16_t{0})));
        }
        storage.clear();
    }
    ~VirtualReference() { if (stream) { waveInReset(stream);waveInUnprepareHeader(stream,&header,sizeof(header));waveInClose(stream); } }
} reference;
struct Scratch {
    std::filesystem::path path;
    ~Scratch(){std::error_code ec;std::filesystem::remove(path,ec);}
};
void verify(HWND window, RecordingAudio audio) {
    started=stopped=false;done=E_PENDING;
    virtual_test::pre_encode.clear();
    Scratch file{std::filesystem::temp_directory_path()/ (L"wsnip-tone-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(static_cast<int>(audio))+L".mp4")};
    RecordingWorker worker;
    RecordingOptions options{RecordingFormat::Mp4,RecordingQuality::Standard,30,audio,false};
    check(worker.start(window,{140,140,460,320},options,60,96,file.path),"launch native encoder");
    const int fault=virtual_test::fault;
    if (fault==8) {
        try{pump(12000,true);}catch(const std::exception&){ }
        worker.join();
        check(!started&&stopped&&done==AUDCLNT_E_DEVICE_INVALIDATED,"first activation must fail");
        std::puts("Initial failure reported, recording never started");return;
    }
    pump(12000,true);
    std::printf("Started fault=%d\n",fault);std::fflush(stdout);
    const int active = fault ? 3250 : 1650;
    reference.mark(false);pump(active);reference.mark(true);
    const auto alert1 = worker.interrupted_audio();
    std::printf("Pause fault=%d alert=%d\n",fault,int(alert1));std::fflush(stdout);
    worker.pause(true);
    const auto paused=worker.elapsed();
    pump(650);
    check(worker.elapsed()==paused,"pause elapsed during pause");
    worker.pause(false);
    reference.mark(false);pump(active);reference.mark(true);
    const auto alert2 = worker.interrupted_audio();
    std::printf("Finish fault=%d alert=%d\n",fault,int(alert2));std::fflush(stdout);
    worker.finish();
    const auto duration=worker.elapsed();
    pump(15000,false,true);worker.join();
    std::printf("Result fault=%d alert1=%d alert2=%d resets=%d segments=%d\n",virtual_test::fault,int(alert1),int(alert2),
        virtual_test::resets,virtual_test::segments);
    if(fault) check(virtual_test::opened==2,"only the two selected audio devices");
    if(fault==1) check(virtual_test::resets>=2&&virtual_test::resets<=4&&alert1==RecordingAudio::None&&alert2==RecordingAudio::None,"single recovery");
    if(fault==2) check(virtual_test::resets==4&&alert1==RecordingAudio::Microphone&&alert2==RecordingAudio::Microphone,"bounded interruption recovery");
    if(fault==3) check(virtual_test::resets==0&&alert1==RecordingAudio::Microphone&&alert2==RecordingAudio::Microphone,"device closure without switching microphones");
    if(fault==4) check(alert1==RecordingAudio::None&&alert2==RecordingAudio::Microphone,"no mic on resume");
    if(fault==5) check(alert1==RecordingAudio::System&&alert2==RecordingAudio::System,"loopback lost");
    if(fault==6) check(alert1==RecordingAudio::None&&alert2==RecordingAudio::Both,"lost both on resume");
    if(fault==7) check(alert1==RecordingAudio::None&&alert2==RecordingAudio::System,"no loopback on resume");
    Mp4ClipReader reader;
    hr(reader.open(file.path,true),"decode AAC");
    std::printf("clip mode=%d recorded=%lld media=%lld size=%dx%d audio=%d\n",int(audio),static_cast<long long>(duration),
       static_cast<long long>(reader.info().duration),reader.info().size.x,reader.info().size.y,reader.info().audio);
    check(reader.info().size==Point{320,180},"recording dimensions");
    check(std::abs(reader.info().duration-duration)<media_second/8,"media duration");
    check(reader.info().audio==(audio!=RecordingAudio::None),"requested audio track");
    if(audio==RecordingAudio::None)return;
    ClipSample sample;
    std::vector<int16_t> pcm,chunk;
    int packets=0,video=0;
    int64_t end=0;bool complete=false;
    for(int i=0;i<800;++i){
        hr(reader.read(sample,true),"decode sample");
        if(sample.kind==ClipSample::Kind::End){complete=true;break;}
        if(sample.kind==ClipSample::Kind::Video)++video;
        if(sample.kind!=ClipSample::Kind::Audio)continue;
        hr(reader.audio(sample,chunk),"decode samples");
        end=sample.time+static_cast<int64_t>(chunk.size()/2)*media_second/48000;
        pcm.insert(pcm.end(),chunk.begin(),chunk.end()); ++packets;
    }
    std::printf("track packets=%d video=%d samples=%zu end=%lld\n",packets,video,pcm.size()/2,static_cast<long long>(end));
    check(complete&&packets>20&&video>0&&std::abs(end-duration)<media_second/8,"audio timeline matches video");
    bool good=true;
    for(bool second:{false,true}){
        const auto& before=virtual_test::pre_encode;
        const double raw_s=amplitude(before,550,second),raw_m=amplitude(before,1450,second),raw_n=amplitude(before,2050,second);
        std::printf("pre mode=%d afterPause=%d system550=%.2f mic1450=%.2f control2050=%.2f\n",int(audio),int(second),raw_s,raw_m,raw_n);
        const double render=amplitude(pcm,550,second), mic=amplitude(pcm,1450,second), noise=amplitude(pcm,2050,second);
        std::printf("tone mode=%d afterPause=%d system550=%.2f mic1450=%.2f control2050=%.2f\n",int(audio),int(second),render,mic,noise);
        const auto audible=[&](double v){return v>std::max(60.0,noise*4);};
        const auto absent=[&](double v){return v<std::max(60.0,noise*4);};
        const bool missing_mic=audio==RecordingAudio::System||fault==2||fault==3||(second&&(fault==4||fault==6));
        const bool missing_system=audio==RecordingAudio::Microphone||fault==5||(second&&(fault==6||fault==7));
        good &= (missing_system?absent(render):audible(render)) && (missing_mic?absent(mic):audible(mic));
    }
    check(good,"source frequency selection");
}
}
int main(int argc,char** argv) {
    int group=argc==2?std::atoi(argv[1]):0;
    if(group<1||group>7)return 2;
    wchar_t machine[48]{};
    DWORD count=48;
    if (!GetComputerNameW(machine,&count)||lstrcmpiW(machine,L"WSnip-QA"))return 77;
    const bool independent=group>=6;
    if(independent)group-=2;
    if (!GetEnvironmentVariableW(L"WSNIP_VM_SYNTHESIZED_INPUT",nullptr,0))return 77;
    virtual_test::synthetic_only=true;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)))return 2;
    int errors=0;
    try{
        WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpfnWndProc=window_proc;
        cls.hbrBackground=static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH));
        cls.lpszClassName=L"WSnip.ToneFrame";
        check(RegisterClassW(&cls)!=0,"register pattern");
        const auto hwnd=CreateWindowExW(WS_EX_TOPMOST,cls.lpszClassName,L"Synthetic test",WS_VISIBLE|WS_POPUP,
                      105,105,410,280,nullptr,nullptr,cls.hInstance,nullptr);
        check(hwnd!=nullptr,"create pattern");UpdateWindow(hwnd);DwmFlush();
        Speaker tone;tone.play();if(independent)reference.start();pump(1000);
        const int first=group==1?8:group==2?11:group==3?14:group==4?0:4;
        const int last=group==1?11:group==2?14:group==3?16:group==4?4:8;
        for(int run=first; run<last;++run){
            static constexpr RecordingAudio modes[] = {RecordingAudio::System,RecordingAudio::Microphone,RecordingAudio::Both,
                RecordingAudio::None,RecordingAudio::Both,RecordingAudio::Microphone,RecordingAudio::Both,RecordingAudio::System};
            const auto mode=run<8?modes[run]:RecordingAudio::Both;
            virtual_test::fault = run<8?0:run-7;
            virtual_test::resets=virtual_test::segments=virtual_test::opened=0;
            std::printf("Begin tone mode %d fault=%d\n",int(mode),virtual_test::fault);std::fflush(stdout);
            try { verify(hwnd,mode); }
            catch(const std::exception& e){std::printf("Mode %d failed: %s\n",int(mode),e.what());++errors;}
            std::fflush(stdout);
        }
        reference.stop();
        DestroyWindow(hwnd);
    }catch(const std::exception& e){std::printf("Error: %s\n",e.what());++errors;}
    CoUninitialize();
    return errors?1:0;
}
