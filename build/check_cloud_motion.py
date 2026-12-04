import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
source = (ROOT / 'src/render/Clouds3D.cpp').read_text(encoding='utf-8')
clock_source = (ROOT / 'src/core/Clock.cpp').read_text(encoding='utf-8')


def function(name):
    match = re.search(r'static void\n' + name + r'\(void\)\n\{.*?^\}', source, re.S | re.M)
    assert match, name
    return match.group(0)


motion = function('UpdateCloudMotion')
frame = function('UpdateFrameConstants').split('\n\tCVector sun =', 1)[0] + '\n}'
globals_source = '\n'.join(re.findall(
    r'^static (?:uint32 ms_nFrame|float ms_time|double ms_elapsed|double ms_windTravel|double ms_motionLastTime|float ms_wind|float ms_rain);$',
    source, re.M))
for token in ('REVC_WATERTEST_TIMESCALE', 'REVC_CLOUD_FREEZE', 'ClockTimeScale'):
    assert token not in source + clock_source, token
assert 'float2 drift = wdir*(windParams.z*kLayerSpeed[layer]*flowMul);' in source
assert 'float2 uv2 = rot2(uv*1.13, 0.54) + float2(0.37, 0.71);' in source
assert 'float cLayer[4] = { 0.95f, 1.65f, 2.25f, 0.95f };' in source
assert 'b.r*0.20' not in source
assert '(0.65 + 0.35*detail)' not in source

harness = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
using uint32 = unsigned;
template <typename T> T clamp(T x, T a, T b) { return std::max(a, std::min(x, b)); }
static double wall = 100.0;
static bool paused;
static uint32 frameNumber;
struct CTimer {
    static bool GetIsPaused() { return paused; }
    static uint32 GetFrameCounter() { return frameNumber; }
};
struct CWeather { static float WindClipped, Rain; };
float CWeather::WindClipped;
float CWeather::Rain;
static double NowSeconds() { return wall; }
''' + globals_source + '\n' + motion + '\n' + frame + r'''
static void reset() {
    wall = 100.0;
    paused = false;
    frameNumber = 1;
    ms_nFrame = 0;
    ms_time = 0;
    ms_elapsed = ms_windTravel = ms_motionLastTime = 0;
    CWeather::WindClipped = 0.4f;
    CWeather::Rain = 0;
    UpdateFrameConstants();
}
static void tick(double dt, float wind) {
    wall += dt;
    CWeather::WindClipped = wind;
    ++frameNumber;
    UpdateFrameConstants();
}
int main() {
    const double savedTime = 21272.567, dt = 1.0/60.0;
    const double oldBefore = savedTime*(0.0012 + 0.0048*0.4000);
    const double oldAfter = (savedTime + dt)*(0.0012 + 0.0048*0.3999);
    assert(oldAfter < oldBefore);
    std::printf("Old formula reproduces reverse travel: %.8f UV/frame\n", oldAfter-oldBefore);
    double priorResult = 0;
    for (int fps : {30, 60, 120}) {
        reset();
        double expected = 0;
        for (int i = 0; i < fps*7200; ++i) {
            float wind = (i/fps)%120 < 60 ? 0.4f : 0.0f;
            double before = ms_windTravel;
            tick(1.0/fps, wind);
            const double delta = ms_windTravel-before;
            assert(delta > 0 && delta <= 0.006/fps + 1e-10);
            expected += (0.0012 + 0.0048*wind)/fps;
            double once = ms_windTravel;
            UpdateFrameConstants();
            assert(ms_windTravel == once);
        }
        assert(std::abs(ms_windTravel-expected) < 1e-6);
        assert(std::abs(ms_elapsed-7200.0) < 1e-5);
        if (priorResult > 0) assert(std::abs(priorResult-ms_windTravel) < 1e-6);
        priorResult = ms_windTravel;
        std::printf("PASS %dfps: 2h wind switches incl. calm; travel=%.8f, mirror does not double-step\n", fps, ms_windTravel);
    }
    reset();
    tick(dt, 0.4f);
    double before = ms_windTravel;
    paused = true;
    for (int i = 0; i < 600; ++i) tick(dt, 1);
    assert(ms_windTravel == before);
    paused = false;
    tick(dt, 0);
    assert(ms_windTravel > before && ms_windTravel-before < 0.000021);
    before = ms_windTravel;
    tick(3600.0, 1);
    assert(ms_windTravel-before <= 0.000600001);
    before = ms_windTravel;
    tick(-10.0, 1);
    assert(ms_windTravel == before);
    std::puts("PASS pause/resume, long render gaps and backward timer sample; no catch-up teleport");
    reset();
    tick(dt, 0.4f);
    before = ms_windTravel;
    tick(dt, 0.3999f);
    assert(ms_windTravel > before);
    std::printf("New formula stays forward: %.8f UV/frame\n", ms_windTravel-before);
    std::puts("PASS removed multiplier/freeze hooks, coherent second sample, fixed angular scale and low-noise body shading");
}
'''
compiler = shutil.which('g++')
assert compiler, 'g++ is required for the native motion regression'
with tempfile.TemporaryDirectory(prefix='cloud-motion-') as tmp:
    cpp = Path(tmp) / 'motion.cpp'
    exe = Path(tmp) / 'motion.exe'
    cpp.write_text(harness, encoding='ascii')
    subprocess.run([compiler, '-std=c++11', '-O2', str(cpp), '-o', str(exe)], check=True)
    env = os.environ.copy()
    env['REVC_WATERTEST_TIMESCALE'] = '20'
    env['REVC_CLOUD_FREEZE'] = '1'
    subprocess.run([str(exe)], env=env, check=True)
