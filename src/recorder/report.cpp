#include "recorder/report.hpp"
#include "core/paths.hpp"

#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ModernUnlock::Flight {

namespace {

std::string Html(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (const char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default:  out += c;
        }
    }
    return out;
}

template <size_t N>
std::string Text(const char (&s)[N]) {
    return Html(CleanText(s, N));
}

template <typename... Args>
void Append(std::string& out, const char* fmt, Args... args) {
    char buf[512];
    const int n = std::snprintf(buf, sizeof(buf), fmt, args...);
    if (n > 0) out.append(buf, std::min<size_t>(static_cast<size_t>(n), sizeof(buf) - 1));
}

struct Badge {
    const char* css;
    const char* icon;
    const char* word;
};

Badge BadgeFor(Level level) {
    switch (level) {
    case Level::Good:    return { "good", "&#10003;", "Good" };
    case Level::Info:    return { "info", "i", "Info" };
    case Level::Warning: return { "warn", "!", "Warning" };
    default:             return { "bad", "&#10005;", "Problem" };
    }
}

const char* const kStyle = R"CSS(
:root{color-scheme:light dark;--page:#f9f9f9;--card:#fff;--ink:#191919;--ink2:#666;--grid:#e7e7e7;--axis:#c2c2c2;--line:rgba(11,11,11,.1);--s1:#257de0;--s3:#00b894;--good:#0aac23;--warn:#fbb315;--bad:#dc3c3d;--info:#666}
@media(prefers-color-scheme:dark){:root{--page:#0b0b0b;--card:#191919;--ink:#efefef;--ink2:#9c9c9c;--grid:#303030;--axis:#474747;--line:rgba(255,255,255,.1);--s1:#338ced;--s3:#00a888;--info:#9c9c9c}}
*{box-sizing:border-box}
body{margin:0;background:var(--page);color:var(--ink);font:16px/1.55 system-ui,-apple-system,"Segoe UI",sans-serif}
main{max-width:920px;margin:0 auto;padding:40px 24px 64px}
h1{font-size:32px;line-height:1.2;margin:0 0 12px;text-wrap:balance}
h2{font-size:18px;margin:40px 0 12px}
p{margin:0 0 12px;max-width:70ch}
.meta,.note{color:var(--ink2);font-size:14px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:20px}
.tiles{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:12px;margin-top:28px}
.tiles .card{padding:14px 16px}
.tiles b{display:block;font-size:26px;font-weight:600;line-height:1.25}
.tiles span{color:var(--ink2);font-size:14px}
ul.findings{list-style:none;margin:0;padding:0;display:grid;gap:14px}
ul.findings li{display:grid;grid-template-columns:24px 1fr;gap:12px}
ul.findings h3{font-size:16px;margin:0}
ul.findings p{margin:0;color:var(--ink2)}
.badge{width:22px;height:22px;border-radius:50%;display:grid;place-items:center;font-size:13px;font-weight:700;color:#fff;background:var(--info);margin-top:2px}
.badge.good{background:var(--good)}.badge.warn{background:var(--warn);color:#0b0b0b}.badge.bad{background:var(--bad)}
ol{margin:0;padding-left:22px}ol li{margin:0 0 8px;max-width:70ch}
figure{margin:0 0 16px}figcaption{font-weight:600;margin-bottom:2px}
.plot{position:relative;margin-top:8px}
.plot svg{display:block;width:100%;height:220px;outline-offset:4px}
.plot text{fill:var(--ink2);font-size:12px;font-variant-numeric:tabular-nums}
.tip{position:absolute;top:0;pointer-events:none;background:var(--card);border:1px solid var(--line);border-radius:6px;padding:6px 10px;font-size:13px;color:var(--ink2);white-space:nowrap;box-shadow:0 2px 8px rgba(0,0,0,.15)}
.tip b{color:var(--ink);font-size:15px}
.scroll{overflow-x:auto}
table{border-collapse:collapse;width:100%;font-size:14px}
th{font-weight:600;color:var(--ink2);text-align:left}
th,td{padding:6px 12px 6px 0;border-bottom:1px solid var(--grid);vertical-align:top}
td.n,th.n{text-align:right;font-variant-numeric:tabular-nums;white-space:nowrap}
.bar{height:12px;margin-top:5px;border-radius:0 4px 4px 0;background:var(--s1);min-width:2px}
details{margin-top:10px}summary{cursor:pointer;color:var(--ink2);font-size:14px}
code{font:13px/1.5 ui-monospace,Consolas,monospace;overflow-wrap:anywhere}
)CSS";

// Draws one line chart into each <div class="plot" data-chart="...">, with a crosshair for mouse and keyboard.
const char* const kScript = R"JS(
const NS='http://www.w3.org/2000/svg';
const clock=s=>{const h=Math.floor(s/3600),m=Math.floor(s/60)%60,x=String(s%60).padStart(2,'0');return h?h+':'+String(m).padStart(2,'0')+':'+x:m+':'+x};
const nice=(max,n)=>{const r=max/n,p=10**Math.floor(Math.log10(r)),m=r/p;return (m<=1?1:m<=2?2:m<=5?5:10)*p};
function chart(box){
  const c=DATA[box.dataset.chart],W=Math.max(280,box.clientWidth),H=220,L=46,R=12,T=14,B=26;
  box.textContent='';
  const el=(n,a,t)=>{const e=document.createElementNS(NS,n);for(const k in a)e.setAttribute(k,a[k]);if(t!=null)e.textContent=t;return e};
  const svg=el('svg',{viewBox:`0 0 ${W} ${H}`,width:W,height:H,role:'img','aria-label':c.label,tabindex:0});
  const x0=c.x[0],x1=Math.max(c.x[c.x.length-1],x0+1),top=Math.max(c.ref?c.ref.v*1.25:0,...c.y)||1;
  const step=nice(top,4),ymax=Math.ceil(top/step)*step;
  const X=v=>L+(v-x0)/(x1-x0)*(W-L-R),Y=v=>T+(1-v/ymax)*(H-T-B);
  for(let v=0;v<=ymax+1e-9;v+=step){
    svg.append(el('line',{x1:L,x2:W-R,y1:Y(v),y2:Y(v),stroke:v?'var(--grid)':'var(--axis)'}),el('text',{x:L-8,y:Y(v)+4,'text-anchor':'end'},v.toLocaleString('en')));
  }
  const steps=[1,2,5,10,15,30,60,120,300,600,900,1800,3600,7200,14400],tick=steps.find(s=>(x1-x0)/s<=W/110)||28800;
  for(let v=Math.ceil(x0/tick)*tick;v<=x1;v+=tick)svg.append(el('text',{x:Math.min(X(v),W-R-14),y:H-6,'text-anchor':'middle'},clock(v)));
  let d='';c.x.forEach((x,i)=>{d+=(i&&x-c.x[i-1]<=c.gap?'L':'M')+X(x).toFixed(1)+' '+Y(c.y[i]).toFixed(1)});
  svg.append(el('path',{d,fill:'none',stroke:'var(--s1)','stroke-width':2,'stroke-linejoin':'round','stroke-linecap':'round'}));
  if(c.ref)svg.append(el('line',{x1:L,x2:W-R,y1:Y(c.ref.v),y2:Y(c.ref.v),stroke:'var(--ink2)','stroke-width':1.5,'stroke-dasharray':'6 4'}),el('text',{x:L+4,y:Y(c.ref.v)-6},c.ref.t));
  const n=c.x.length-1;
  if(c.end)svg.append(el('circle',{cx:X(c.x[n]),cy:Y(c.y[n]),r:5,fill:'var(--bad)',stroke:'var(--card)','stroke-width':2}));
  const hair=el('line',{y1:T,y2:H-B,stroke:'var(--axis)',visibility:'hidden'}),dot=el('circle',{r:4,fill:'var(--s1)',stroke:'var(--card)','stroke-width':2,visibility:'hidden'});
  svg.append(hair,dot);box.append(svg);
  const tip=document.createElement('div');tip.className='tip';tip.hidden=true;box.append(tip);
  let at=n;
  const show=i=>{at=i;const px=X(c.x[i]);hair.setAttribute('x1',px);hair.setAttribute('x2',px);dot.setAttribute('cx',px);dot.setAttribute('cy',Y(c.y[i]));
    hair.setAttribute('visibility','visible');dot.setAttribute('visibility','visible');
    const b=document.createElement('b');b.textContent=c.y[i].toLocaleString('en')+' '+c.unit;tip.replaceChildren(b,' at '+clock(c.x[i])+(c.note&&c.note[i]?' · '+c.note[i]:''));
    tip.hidden=false;const k=box.clientWidth/W,w=tip.offsetWidth;tip.style.left=Math.max(0,Math.min(px*k+12+w>box.clientWidth?px*k-12-w:px*k+12,box.clientWidth-w))+'px'};
  const hide=()=>{tip.hidden=true;hair.setAttribute('visibility','hidden');dot.setAttribute('visibility','hidden')};
  svg.onpointermove=e=>{const r=svg.getBoundingClientRect(),v=x0+((e.clientX-r.left)/r.width*W-L)/(W-L-R)*(x1-x0);let b=0;c.x.forEach((x,i)=>{if(Math.abs(x-v)<Math.abs(c.x[b]-v))b=i});show(b)};
  svg.onpointerleave=hide;svg.onblur=hide;svg.onfocus=()=>{if(svg.matches(':focus-visible'))show(at)};
  svg.onkeydown=e=>{const k={ArrowLeft:-1,ArrowRight:1,PageUp:-10,PageDown:10}[e.key];if(k){e.preventDefault();show(Math.max(0,Math.min(n,at+k)))}else if(e.key==='Escape')hide()};
}
const all=()=>document.querySelectorAll('.plot').forEach(chart);
all();let last=innerWidth;addEventListener('resize',()=>{if(innerWidth!==last){last=innerWidth;all()}});
)JS";

const char* StateNote(uint8_t flags) {
    if (flags & kLoading) return "loading";
    if (flags & kBackground) return "in background";
    if (flags & kMenu) return "menu";
    if (flags & kCutscene) return "cutscene";
    return "";
}

template <typename RingT, typename Fn>
void Series(std::string& out, const char* name, const RingT& ring, Fn value) {
    out += name;
    out += ":[";
    for (uint32_t i = 0; i < ring.Count(); ++i) {
        if (i) out += ',';
        value(ring.At(i));
    }
    out += ']';
}

void AppendData(std::string& out, const File& f, bool endedBadly) {
    out += "const DATA={fps:{label:'Frames per second over time',unit:'FPS',gap:3,";
    Series(out, "x", f.seconds, [&](const Sample& s) { Append(out, "%u", s.second); });
    out += ',';
    Series(out, "y", f.seconds, [&](const Sample& s) { Append(out, "%u", s.fps); });
    out += ',';
    Series(out, "note", f.seconds, [&](const Sample& s) { Append(out, "'%s'", StateNote(s.flags)); });
    if (endedBadly) out += ",end:1";
    out += "},mem:{label:'Memory left over time',unit:'MB left',ref:{v:256,t:'getting critical: 256 MB'},";
    if (f.minutes.Count() >= 5) {
        out += "gap:200,";
        Series(out, "x", f.minutes, [&](const Sample& s) { Append(out, "%u", s.second); });
        out += ',';
        Series(out, "y", f.minutes, [&](const Sample& s) { Append(out, "%u", s.roomMB); });
    } else {
        out += "gap:3,";
        Series(out, "x", f.seconds, [&](const Sample& s) { Append(out, "%u", s.second); });
        out += ',';
        Series(out, "y", f.seconds, [&](const Sample& s) { Append(out, "%u", s.roomMB); });
    }
    if (endedBadly) out += ",end:1";
    out += "}};\n";
}

void Tile(std::string& out, const std::string& value, const char* label) {
    out += "<div class=\"card\"><b>" + Html(value) + "</b><span>" + label + "</span></div>\n";
}

std::string Number(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.0f", static_cast<double>(v));
    return buf;
}

void AppendStutterTable(std::string& out, const File& f) {
    static const char* const kNames[] = { "The game's own work (processor)", "Loading from disk", "Graphics card or driver",
                                          "Memory was short", "Scene change, loading or alt-tab" };
    uint32_t most = 1;
    for (const uint32_t ms : f.hitchMs) most = std::max(most, ms);
    out += "<h2>What caused stutter</h2><div class=\"card scroll\"><table><tr><th>Cause</th><th class=\"n\">Stutters</th>"
           "<th class=\"n\">Time lost</th><th style=\"width:35%\"></th></tr>\n";
    for (size_t i = 0; i < std::size(kNames); ++i) {
        if (f.hitchCount[i] == 0) continue;
        Append(out, "<tr><td>%s</td><td class=\"n\">%u</td><td class=\"n\">%.1f s</td>", kNames[i], f.hitchCount[i],
               f.hitchMs[i] / 1000.0);
        Append(out, "<td><div class=\"bar\" style=\"width:%u%%\"></div></td></tr>\n",
               static_cast<uint32_t>(static_cast<uint64_t>(f.hitchMs[i]) * 100 / most));
    }
    out += "</table></div>\n";
}

void AppendTimeline(std::string& out, const File& f) {
    out += "<h2>Last events</h2><div class=\"card scroll\"><table><tr><th class=\"n\">Time</th><th>What happened</th></tr>\n";
    // Small stutters are only interesting right before the end; elsewhere they would push everything else out.
    const uint32_t count = f.events.Count();
    std::vector<const Event*> shown;
    for (uint32_t i = count; i-- > 0 && shown.size() < 40;) {
        const Event& e = f.events.At(i);
        if (e.type == EventType::Hitch && e.value < 250 && e.ms + 60000 < f.aliveMs) continue;
        shown.push_back(&e);
    }
    for (size_t i = shown.size(); i-- > 0;) {
        const Event& e = *shown[i];
        const std::string text = Describe(e);
        if (text.empty()) continue;
        out += "<tr><td class=\"n\">" + Clock(e.ms) + "</td><td>" + Html(text) + "</td></tr>\n";
    }
    if (f.exitKind == ExitKind::Crash) {
        out += "<tr><td class=\"n\">" + Clock(f.crashMs) + "</td><td><b>Crash</b></td></tr>\n";
    }
    out += "</table></div>\n";
}

void AppendMinuteTable(std::string& out, const File& f) {
    if (f.minutes.Count() == 0) return;
    out += "<details><summary>Values as a table, minute by minute</summary><div class=\"scroll\"><table><tr>"
           "<th class=\"n\">Time</th><th class=\"n\">FPS</th><th class=\"n\">Longest frame</th><th class=\"n\">Stutters</th>"
           "<th class=\"n\">Memory left</th><th class=\"n\">Streaming</th></tr>\n";
    for (uint32_t i = 0; i < f.minutes.Count(); ++i) {
        const Sample& s = f.minutes.At(i);
        Append(out, "<tr><td class=\"n\">%s</td><td class=\"n\">%u</td><td class=\"n\">%u ms</td><td class=\"n\">%u</td>"
                    "<td class=\"n\">%u MB</td><td class=\"n\">%u%%</td></tr>\n",
               Clock(s.second * 1000).c_str(), s.fps, s.worstMs, s.hitches, s.roomMB, s.streamingPercent);
    }
    out += "</table></div></details>\n";
}

void AppendStack(std::string& out, const File& f) {
    const uint32_t count = std::min<uint32_t>(f.crash.frameCount, static_cast<uint32_t>(std::size(f.crash.frames)));
    if (f.exitKind != ExitKind::Crash || count == 0) return;
    out += "<details><summary>For developers: return addresses on the stack</summary><p><code>";
    for (uint32_t i = 0; i < count; ++i) {
        out += Text(f.crash.frames[i].module);
        Append(out, "+0x%X<br>", f.crash.frames[i].rva);
    }
    out += "</code></p></details>\n";
}

bool WriteFileUtf8(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
    CloseHandle(h);
    return ok;
}

} // namespace

std::string BuildHtml(const File& f, const Analysis& a) {
    std::string out;
    out.reserve(96 * 1024);
    out += "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\"><meta name=\"viewport\" "
           "content=\"width=device-width,initial-scale=1\"><title>GTA IV session report</title><style>";
    out += kStyle;
    out += "</style></head><body><main>\n";

    out += "<h1>" + Html(a.headline) + "</h1>\n<p>" + Html(a.summary) + "</p>\n";
    Append(out, "<p class=\"meta\">Session of %u-%02u-%02u, %02u:%02u", f.startYear, f.startMonth, f.startDay, f.startHour,
           f.startMinute);
    if (f.gpu[0]) out += " &middot; " + Text(f.gpu);
    if (f.width) Append(out, " &middot; %u&times;%u", f.width, f.height);
    if (f.frames) out += f.vulkan ? " &middot; DXVK" : " &middot; Direct3D 9";
    if (f.gameVersion[0]) out += " &middot; game " + Text(f.gameVersion);
    out += " &middot; ModernUnlock " + Text(f.modVersion);
    if (f.companion) out += " with FusionFix";
    out += "</p>\n";

    out += "<div class=\"tiles\">\n";
    Tile(out, Clock(f.exitKind == ExitKind::Crash ? f.crashMs : f.exitMs ? f.exitMs : f.aliveMs), "Session length");
    if (f.playedFrames > 0) {
        Tile(out, Number(a.averageFps), "Average FPS");
        Tile(out, Number(a.low1Fps), "FPS in the slowest 1% of frames");
        Tile(out, std::to_string(a.hitches), "Noticeable stutters");
    }
    if (f.minRoomMB != UINT32_MAX) Tile(out, std::to_string(f.minRoomMB) + " MB", "Least memory left");
    out += "</div>\n";

    if (!a.advice.empty()) {
        out += "<h2>What to try</h2><div class=\"card\"><ol>\n";
        for (const std::string& s : a.advice) out += "<li>" + Html(s) + "</li>\n";
        out += "</ol></div>\n";
    }

    if (!a.findings.empty()) {
        out += "<h2>What the recorder saw</h2><div class=\"card\"><ul class=\"findings\">\n";
        for (const Finding& x : a.findings) {
            const Badge b = BadgeFor(x.level);
            Append(out, "<li><span class=\"badge %s\" role=\"img\" aria-label=\"%s\">%s</span>", b.css, b.word, b.icon);
            out += "<div><h3>" + Html(x.title) + "</h3><p>" + Html(x.text) + "</p></div></li>\n";
        }
        out += "</ul></div>\n";
    }

    const bool charts = f.seconds.Count() >= 5 && f.frames > 0;
    const bool endedBadly = a.verdict == Verdict::Crash || a.verdict == Verdict::Froze || a.verdict == Verdict::Vanished;
    const char* const endNote = a.verdict == Verdict::Crash ? ". The red dot is the crash."
                              : a.verdict == Verdict::Froze ? ". The red dot is where the game froze."
                              : endedBadly ? ". The red dot is where the recording stops." : "";
    if (charts) {
        out += "<h2>The session in numbers</h2><div class=\"card\">\n"
               "<figure><figcaption>Frames per second</figcaption><div class=\"note\">Last 15 minutes at most";
        out += endNote;
        out += "</div><div class=\"plot\" data-chart=\"fps\"></div></figure>\n"
               "<figure><figcaption>Memory left in the game's 4 GB</figcaption><div class=\"note\">";
        out += f.minutes.Count() >= 5 ? "Whole session, lowest value of each minute" : "Last 15 minutes at most";
        out += endNote;
        out += "</div><div class=\"plot\" data-chart=\"mem\"></div></figure>\n";
        AppendMinuteTable(out, f);
        out += "</div>\n";
    }
    if (std::any_of(std::begin(f.hitchCount), std::end(f.hitchCount), [](uint32_t n) { return n > 0; })) {
        AppendStutterTable(out, f);
    }
    if (f.events.Count() > 0 || f.exitKind == ExitKind::Crash) AppendTimeline(out, f);
    AppendStack(out, f);

    out += "<p class=\"note\" style=\"margin-top:32px\">Written by GTAIV.ModernUnlock on this PC. Nothing was sent "
           "anywhere. The causes above are the most likely ones, judged from the recording, not certainties.</p>\n</main>\n";
    if (charts) {
        out += "<script>";
        AppendData(out, f, endedBadly);
        out += kScript;
        out += "</script>\n";
    }
    out += "</body></html>\n";
    return out;
}

bool IsWorthReporting(const File& f) {
    return f.frames > 0 || f.exitKind == ExitKind::Crash || f.aliveMs >= 20000;
}

std::wstring WriteReport(const File& f, const Analysis& a, const std::wstring& folder, size_t keep) {
    const std::string html = BuildHtml(f, a);
    const std::wstring latest = folder + L"Last session report.html";
    if (!WriteFileUtf8(latest, html)) return {};

    const std::wstring archive = folder + L"reports\\";
    if (Paths::EnsureFolder(archive)) {
        const SYSTEMTIME st{ f.startYear, f.startMonth, 0, f.startDay, f.startHour, f.startMinute, f.startSecond, 0 };
        WriteFileUtf8(archive + L"session-" + Paths::TimeStamp(st) + L".html", html);
        Paths::PruneFiles(archive, L"session-*.html", keep);
    }
    return latest;
}

} // namespace ModernUnlock::Flight
