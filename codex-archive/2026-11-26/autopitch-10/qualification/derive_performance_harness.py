from pathlib import Path
import hashlib
q=Path(__file__).resolve().parent
base=q.parents[1]/'autopitch-recovery/source/plugins/auto-pitch/tools/auto_pitch_au_recovery_probe.mm'
s=base.read_text()
assert hashlib.sha256(base.read_bytes()).hexdigest()=='ed61cb53861a6434c4b53922709fadd0b0f4950d9069b857b2f38fc5c2ef062b','v8 source changed'
helper=r'''
// v10 measurement additions. AudioUnitRender is timed without preroll; all
// host analysis, pacing, logging and record appends occur outside that interval.
int hostBlockSize() {
    const char* text=std::getenv("AUTOPITCH_HOST_BLOCK_SIZE");
    if(!text)return 512;
    const std::string value(text);
    for(int size:{64,128,256,512,1024})if(value==std::to_string(size))return size;
    throw std::runtime_error("AUTOPITCH_HOST_BLOCK_SIZE must be 64,128,256,512,1024");
}
double callbackBudgetMs(int frames,double rate) {
    if(frames<=0||!std::isfinite(rate)||rate<=0)throw std::runtime_error("invalid callback budget");
    return 1000.0*frames/rate;
}
bool exceedsCallbackBudget(double ms,int frames,double rate) {
    if(!std::isfinite(ms)||ms<0)throw std::runtime_error("invalid callback duration");
    return ms>callbackBudgetMs(frames,rate);
}
struct TimingRow {long frame;int count,profile;double rate,wall,cpu;};
std::vector<TimingRow> timingRows;
void beginTiming(long total,int block,int profiles) {
    timingRows.clear();timingRows.reserve(size_t((total+block-1)/block+10000)*profiles);
}
void addTiming(long frame,int count,int profile,double rate,double wall,double cpu) {
    (void)exceedsCallbackBudget(wall,count,rate);(void)exceedsCallbackBudget(cpu,count,rate);
    timingRows.push_back({frame,count,profile,rate,wall,cpu});
}
void finishTiming() {
    const char* path=std::getenv("AUTOPITCH_TIMING_CSV");std::ofstream csv;
    if(path&&*path){if(std::ifstream(path).good())throw std::runtime_error("timing CSV already exists");csv.open(path);if(!csv)throw std::runtime_error("cannot open timing CSV");csv.precision(17);csv<<"profile,frame,frames,rate,budget_ms,wall_ms,cpu_ms,wall_overrun,cpu_overrun\n";}
    std::map<int,std::vector<const TimingRow*>> groups;
    for(const auto& row:timingRows) {
        groups[row.profile].push_back(&row);
        if(csv)csv<<row.profile<<','<<row.frame<<','<<row.count<<','<<row.rate<<','<<callbackBudgetMs(row.count,row.rate)<<','<<row.wall<<','<<row.cpu<<','<<exceedsCallbackBudget(row.wall,row.count,row.rate)<<','<<exceedsCallbackBudget(row.cpu,row.count,row.rate)<<'\n';
    }
    long cpuFailures=0,batchCpuFailures=0;
    for(const auto& pair:groups) {
        const auto& rows=pair.second;int smallest=capacity,largest=0;long overWall=0,overCpu=0;double maxWallRatio=0,maxCpuRatio=0;
        for(const auto* r:rows){smallest=std::min(smallest,r->count);largest=std::max(largest,r->count);overWall+=exceedsCallbackBudget(r->wall,r->count,r->rate);overCpu+=exceedsCallbackBudget(r->cpu,r->count,r->rate);maxWallRatio=std::max(maxWallRatio,r->wall/callbackBudgetMs(r->count,r->rate));maxCpuRatio=std::max(maxCpuRatio,r->cpu/callbackBudgetMs(r->count,r->rate));}
        if(pair.first<0)batchCpuFailures+=overCpu;else cpuFailures+=overCpu;
        std::printf("CALLBACK_TIMING profile=%d callbacks=%zu first_frames=%d first_wall_ms=%.9f first_cpu_ms=%.9f last_frames=%d last_budget_ms=%.9f last_wall_ms=%.9f last_cpu_ms=%.9f minimum_frames=%d maximum_frames=%d late_wall=%ld late_cpu=%ld max_wall_budget_ratio=%.9f max_cpu_budget_ratio=%.9f\n",pair.first,rows.size(),rows.front()->count,rows.front()->wall,rows.front()->cpu,rows.back()->count,callbackBudgetMs(rows.back()->count,rows.back()->rate),rows.back()->wall,rows.back()->cpu,smallest,largest,overWall,overCpu,maxWallRatio,maxCpuRatio);
    }
    if(csv){csv.flush();if(!csv)throw std::runtime_error("timing CSV write failed");}
    const char* enforce=std::getenv("AUTOPITCH_ENFORCE_CPU_BUDGET");
    if(enforce&&std::string(enforce)!="0"&&std::string(enforce)!="1")throw std::runtime_error("AUTOPITCH_ENFORCE_CPU_BUDGET must be0 or1");
    std::printf("CPU_QUALIFICATION individual_callback_budget_pass=%d late_cpu_callbacks=%ld serial_batch_budget_pass=%d late_cpu_batches=%ld gate_enforced=%d\n",cpuFailures==0,cpuFailures,batchCpuFailures==0,batchCpuFailures,enforce&&std::string(enforce)=="1");
    if(enforce&&std::string(enforce)=="1")verdict(cpuFailures==0&&batchCpuFailures==0,"render-cpu-budget");
    std::printf("TIMING_SCOPE includes_first_callback_and_final_partial; caller_thread_cpu_only; wall_and_cpu_include_clock_overhead; excludes_host_analysis_automation_wakeup_deviceIO; wall_minus_cpu_not_causal_proof; profile_minus1_is_serial_batch\n");
}
void budgetSelfTest() {
    verdict(std::abs(callbackBudgetMs(512,96000)-5.333333333333333)<1e-12,"96k512-budget");
    verdict(!exceedsCallbackBudget(5.,512,96000)&&exceedsCallbackBudget(6.,512,96000),"deadline-positive-and-negative-controls");
    verdict(exceedsCallbackBudget(1.,32,96000)&&!exceedsCallbackBudget(1.,1024,96000),"partial-callback-uses-actual-frame-budget");
    verdict(!exceedsCallbackBudget(callbackBudgetMs(64,48000),64,48000),"exact-budget-is-not-overrun");
    beginTiming(1057,1024,1);addTiming(0,1024,2,96000,1.,.8);addTiming(1024,33,2,96000,1.,.8);
    verdict(timingRows.size()==2&&timingRows.front().frame==0&&timingRows.back().count==33,"first-and-partial-timing-records-kept");
    bool invalid=false;try{callbackBudgetMs(0,48000);}catch(const std::exception&){invalid=true;}verdict(invalid,"zero-frame-budget-rejected");
    timingRows.clear();
}
'''
pos=s.index('void configureHostQos()')
s=s[:pos]+helper+s[pos:]
s=s.replace('void soak(double seconds,bool paced) {','void soak(double seconds,bool paced,double rate=48000,int onlyProfile=-1) {')
s=s.replace('constexpr double rate=48000;constexpr int block=512;const Audio source=fixture(rate,4,true);','''if(rate!=44100&&rate!=48000&&rate!=96000)throw std::runtime_error("soak rate must be44100,48000,96000");
    if(onlyProfile < -1 || onlyProfile >3)throw std::runtime_error("single profile must be0..3");
    const int block=hostBlockSize();const Audio source=fixture(rate,4,true);
    std::vector<int> profiles=onlyProfile<0?std::vector<int>{0,1,2,3}:std::vector<int>{onlyProfile};
    const int profileCount=int(profiles.size());const char* kind=onlyProfile<0?"four-profile":"single-profile";''')
a=s.index('void soak(');b=s.index('\nvoid transposeSoak(',a)
soak=s[a:b]
soak=soak.replace('for(int p=0;p<4;++p)','for(int p:profiles)')
soak=soak.replace('block*sizeof(float),','UInt32(block*sizeof(float)),')
soak=soak.replace('v.durations.reserve(size_t(seconds*rate/block)+1);','v.durations.reserve(size_t(seconds*rate/block)+1);v.cpuDurations.reserve(size_t(seconds*rate/block)+1);')
soak=soak.replace('batchDurations.reserve(size_t(seconds*rate/block)+1);','batchDurations.reserve(size_t(seconds*rate/block)+1);batchCpuDurations.reserve(size_t(seconds*rate/block)+1);')
soak=soak.replace('const long total=long(seconds*rate);','const long total=long(seconds*rate);beginTiming(total,block,profileCount+1);')
soak=soak.replace('kind=four-profile unix_seconds=', 'kind=%s unix_seconds=')
soak=soak.replace('paced=%d instances=4 rate=', 'paced=%d instances=%d rate=')
soak=soak.replace('wallEpochSeconds(),seconds,paced,rate,block);','kind,wallEpochSeconds(),seconds,paced,profileCount,rate,block);')
soak=soak.replace('wallEpochSeconds(),elapsed,seconds);','kind,wallEpochSeconds(),elapsed,seconds);')
soak=soak.replace('const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();batchMs+=ms;v.durations.push_back(ms);if(ms>1000*n/rate)++v.lateBlocks;const double cpuMs=threadCpuMs()-cpuStart;','const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();const double cpuMs=threadCpuMs()-cpuStart;addTiming(pos,n,p,rate,ms,cpuMs);batchMs+=ms;v.durations.push_back(ms);if(ms>callbackBudgetMs(n,rate))++v.lateBlocks;')
soak=soak.replace('batchDurations.push_back(batchMs);','addTiming(pos,n,-1,rate,batchMs,batchCpuMs);batchDurations.push_back(batchMs);')
soak=soak.replace('profiles=4','profiles=%d')
soak=soak.replace('paced,lateBatches);','paced,profileCount,lateBatches);')
soak=soak.replace('1000*block/rate,lateBatches,','profileCount,1000*block/rate,lateBatches,')
soak=soak.replace('lateCpuBatches,batchCpuDurations[','profileCount,lateCpuBatches,batchCpuDurations[')
soak=soak.replace('verdict(!paced||elapsed>=seconds,"soak-duration");','verdict(!paced||elapsed>=seconds,"soak-duration");finishTiming();')
s=s[:a]+soak+s[b:]
s=s.replace('constexpr int block=512;const int envFrames=', 'const int block=hostBlockSize();const int envFrames=')
a=s.index('void transposeSoak(');b=s.index('\nvoid stereoEdges()',a)
t=s[a:b]
t=t.replace('durations.reserve(size_t(seconds*rate/block)+2);','durations.reserve(size_t(seconds*rate/block)+2);cpuDurations.reserve(size_t(seconds*rate/block)+2);')
t=t.replace('const long total=long(seconds*rate);','const long total=long(seconds*rate);beginTiming(total,block,1);')
t=t.replace('const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();durations.push_back(ms);if(ms>1000*n/rate)++lateCallbacks;const double cpuMs=threadCpuMs()-cpuStart;','const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();const double cpuMs=threadCpuMs()-cpuStart;addTiming(pos,n,4,rate,ms,cpuMs);durations.push_back(ms);if(ms>callbackBudgetMs(n,rate))++lateCallbacks;')
t=t.replace('verdict(!paced||elapsed>=seconds,"transpose-soak-duration");','verdict(!paced||elapsed>=seconds,"transpose-soak-duration");finishTiming();')
s=s[:a]+t+s[b:]
s=s.replace('configureHostQos();load(argv[1]);','if(argc==2&&std::string(argv[1])=="budget-self-test"){budgetSelfTest();std::printf("SUMMARY checks=%d failures=%d\\n",checks,failures);return failures?1:0;}\n            configureHostQos();load(argv[1]);')
s=s.replace('if(argc!=4)throw std::runtime_error("soak/accelerated requires seconds");soak(std::stod(argv[3]),requested=="soak");','if(argc!=4&&argc!=5)throw std::runtime_error("soak/accelerated requires seconds and optional rate");soak(std::stod(argv[3]),requested=="soak",argc==5?std::stod(argv[4]):48000);')
needle='            if(requested=="transpose-soak"'
s=s.replace(needle,'''            if(requested=="profile-soak"||requested=="profile-accelerated") {if(argc!=5&&argc!=6)throw std::runtime_error("profile soak requires seconds profile0..3 and optionalrate");const std::string profileText=argv[4];if(profileText!="0"&&profileText!="1"&&profileText!="2"&&profileText!="3")throw std::runtime_error("profile must be0..3");soak(std::stod(argv[3]),requested=="profile-soak",argc==6?std::stod(argv[5]):48000,std::stoi(profileText));std::printf("SUMMARY checks=%d failures=%d\\n",checks,failures);return failures?1:0;}
'''+needle)

# Coordinated sustained-run and resource observations added before v10 freeze.
s=s.replace('#include <mach-o/dyld.h>','#include <mach-o/dyld.h>\n#include <mach/mach.h>\n#include <unistd.h>')
resource=r"""
template<typename T> void preTouch(std::vector<T>& values,size_t count) {
    values.resize(count);values.clear();
}
void resources(const char* stage,double audioSeconds) {
    task_vm_info_data_t info{};mach_msg_type_number_t count=TASK_VM_INFO_COUNT;
    const kern_return_t status=task_info(mach_task_self(),TASK_VM_INFO,reinterpret_cast<task_info_t>(&info),&count);
    if(status!=KERN_SUCCESS)throw std::runtime_error("task resource observation failed");
    std::printf("PROCESS_RESOURCES stage=%s audio_seconds=%.6f resident_bytes=%llu physical_footprint_bytes=%llu virtual_bytes=%llu timing_capacity_bytes=%zu scope=whole_harness_plus_plugin_process\n",stage,audioSeconds,(unsigned long long)info.resident_size,(unsigned long long)info.phys_footprint,(unsigned long long)info.virtual_size,timingRows.capacity()*sizeof(TimingRow));
    std::fflush(stdout);
}
void coordinatedStart(const char* kind) {
    const char* ready=std::getenv("AUTOPITCH_READY_FILE");const char* start=std::getenv("AUTOPITCH_START_FILE");
    if(!ready&&!start)return;
    if(!ready||!start||!*ready||!*start)throw std::runtime_error("both ready and start files are required");
    if(std::ifstream(ready).good())throw std::runtime_error("ready file already exists");
    {std::ofstream output(ready);output.precision(17);output<<"ready "<<kind<<' '<<getpid()<<' '<<wallEpochSeconds()<<'\n';output.flush();if(!output)throw std::runtime_error("cannot publish readiness");}
    const auto timeout=std::chrono::steady_clock::now()+std::chrono::seconds(60);
    double startAt=0;
    while(std::chrono::steady_clock::now()<timeout) {
        std::ifstream input(start);if(input>>startAt)break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if(!std::isfinite(startAt)||startAt<=0||startAt-wallEpochSeconds()>60)throw std::runtime_error("invalid/missing coordinated start time");
    while(wallEpochSeconds()<startAt)std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::printf("COORDINATED_START kind=%s requested_unix=%.9f reached_unix=%.9f\n",kind,startAt,wallEpochSeconds());
}
int reportedLatency(Unit& unit,double rate);
"""
# Unit has not been declared yet at the helper insertion point.
resource=resource.replace('int reportedLatency(Unit& unit,double rate);','')
s=s.replace('void configureHostQos() {',resource+'\nvoid configureHostQos() {')
s=s.replace('timingRows.clear();timingRows.reserve(size_t((total+block-1)/block+10000)*profiles);','timingRows.resize(size_t((total+block-1)/block+10000)*profiles);timingRows.clear();')
helper='int reportedLatency(Unit& unit,double rate) {Float64 value=0;UInt32 bytes=sizeof(value);require(AudioUnitGetProperty(unit.unit,kAudioUnitProperty_Latency,kAudioUnitScope_Global,0,&value,&bytes),"soak latency");return int(std::llround(value*rate));}\n'
s=s.replace('void soak(double seconds',helper+'void soak(double seconds')
a=s.index('void soak(');b=s.index('\nvoid transposeSoak(',a);t=s[a:b]
t=t.replace('double maxWallMinusCpu=0;Audio head,tail;','double maxWallMinusCpu=0;int latency=0,latencyChanges=0;Audio head,tail;')
t=t.replace('v.cpuDurations.reserve(size_t(seconds*rate/block)+1);','preTouch(v.durations,size_t(seconds*rate/block)+1);preTouch(v.cpuDurations,size_t(seconds*rate/block)+1);preTouch(v.head.l,size_t(rate)+block);preTouch(v.tail.l,size_t(rate)+block);v.latency=reportedLatency(*v.unit,rate);')
t=t.replace('batchCpuDurations.reserve(size_t(seconds*rate/block)+1);','preTouch(batchDurations,size_t(seconds*rate/block)+1);preTouch(batchCpuDurations,size_t(seconds*rate/block)+1);')
t=t.replace('const auto began=std::chrono::steady_clock::now();long nextAutomation=0,nextHeartbeat=0;const long total=long(seconds*rate);beginTiming(total,block,profileCount+1);','long nextAutomation=0,nextHeartbeat=0;const long total=long(seconds*rate);beginTiming(total,block,profileCount+1);resources("initial",0);coordinatedStart(kind);const auto began=std::chrono::steady_clock::now();')
t=t.replace('if(pos>=nextHeartbeat){std::printf(', 'if(pos>=nextHeartbeat){resources("heartbeat",pos/rate);for(int p:profiles){auto& v=voices[p];const int currentLatency=reportedLatency(*v.unit,rate);if(currentLatency!=v.latency)++v.latencyChanges;std::printf("LATENCY profile=%d audio_seconds=%.3f declared_samples=%d observed_samples=%d changes=%d\\n",p,pos/rate,v.latency,currentLatency,v.latencyChanges);}std::printf(')
t=t.replace('for(int p:profiles){auto& v=voices[p];std::sort', 'resources("final",seconds);\n    for(int p:profiles){auto& v=voices[p];if(reportedLatency(*v.unit,rate)!=v.latency)++v.latencyChanges;std::sort')
t=t.replace('std::abs(drift)<1,"soak-health', 'std::abs(drift)<1&&v.latencyChanges==0,"soak-health')
s=s[:a]+t+s[b:]
a=s.index('void transposeSoak(');b=s.index('\nvoid stereoEdges()',a);t=s[a:b]
t=t.replace('segment.reserve(segmentFrames);','preTouch(segment,size_t(segmentFrames));')
t=t.replace('cpuDurations.reserve(size_t(seconds*rate/block)+2);','preTouch(durations,size_t(seconds*rate/block)+2);preTouch(cpuDurations,size_t(seconds*rate/block)+2);')
t=t.replace('int semitones=-12;long segmentStart=0;const auto began=', 'int semitones=-12;long segmentStart=0;resources("initial",0);coordinatedStart("transpose");const auto began=')
t=t.replace('if(pos>=nextHeartbeat){std::printf(', 'if(pos>=nextHeartbeat){resources("heartbeat",pos/rate);std::printf(')
t=t.replace('analyse(segmentStart,semitones);const double elapsed=', 'analyse(segmentStart,semitones);resources("final",seconds);const double elapsed=')
s=s[:a]+t+s[b:]

(q/'au-performance-probe-v10.mm').write_text(s)
