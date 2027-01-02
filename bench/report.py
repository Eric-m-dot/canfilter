"""Standalone Phase 4 bench report. Rendering does not recompute the verdict."""
from html import escape

from .protocol import MASK_MODES, MASK_NAMES


_CSS = """
* { box-sizing:border-box }
body { margin:0; color:#173448; background:#edf2f5; font:15px/1.45 "Segoe UI",Arial,sans-serif }
main { max-width:1080px; margin:24px auto; padding:30px 36px; background:white; border-radius:12px }
header,footer,.summary,.case { display:flex; flex-wrap:wrap; align-items:center; gap:8px 16px }
header,footer { justify-content:space-between; color:#425f70; font-size:13px }
header strong { letter-spacing:.11em; text-transform:uppercase; font-size:12px; color:#006d65 }
a { color:#005c77; text-underline-offset:3px; margin-left:16px }
h1 { margin:20px 0 5px; font-size:29px; line-height:1.15 }
h2 { margin:24px 0 8px; font-size:18px; break-after:avoid }
p { margin:5px 0; overflow-wrap:anywhere }
.muted,footer { color:#496475; font-size:13px }
.warning { background:#fff1d8; color:#754107; padding:10px 14px; margin-top:16px; border:1px solid #dfb869 }
.pass { --ink:#00634e; --tint:#e6f6ee }
.fail { --ink:#a32432; --tint:#fff0f0 }
.uncertain { --ink:#814800; --tint:#fff5df }
.summary { margin:18px 0; padding:14px 16px; background:var(--tint); border-left:5px solid var(--ink) }
.summary strong { font-size:22px; color:var(--ink) }
.summary p { flex:1 1 300px; margin:0 }
.metrics { display:grid; grid-template-columns:repeat(4,1fr); gap:12px }
.metric { border-top:2px solid #c9d9df; padding-top:6px; color:#496475; font-size:13px }
.metric b { display:block; font-size:24px; color:#173448; line-height:1.2 }
article { margin-top:12px; border:1px solid #d3e1e6; border-radius:6px; break-inside:avoid }
.case { padding:9px 12px }
.badge { background:var(--tint); color:var(--ink); font-size:12px; font-weight:700; padding:3px 8px; border-radius:4px }
.case span:last-child { flex:1 1 240px; font-size:14px; overflow-wrap:anywhere }
.scroll { overflow-x:auto }
table { border-collapse:collapse; width:100%; white-space:nowrap; font-size:14px; font-variant-numeric:tabular-nums }
td,th { text-align:right; padding:7px 10px; border-top:1px solid #dce6ea }
th { font-weight:600 }
thead { background:#f2f6f8; color:#425f70; font-size:12px }
tr > :first-child,.missing { text-align:left }
.missing { white-space:normal; overflow-wrap:anywhere; font-size:13px }
.issue { color:#a32432; font-weight:700 }
.snap { font-size:13px }
footer { margin-top:22px; border-top:1px solid #c9d9df; padding-top:10px }
@media(max-width:680px) {
  main { margin:0; padding:18px 14px }
  .metrics { grid-template-columns:repeat(2,1fr) }
  a { margin:0 16px 0 0 }
  h1 { font-size:24px }
}
@page { margin:12mm }
@media print {
  body,main { margin:0; padding:0; background:white; font-size:10pt }
  nav { display:none }
  h1 { font-size:19pt; margin:10px 0 3px }
  h2 { font-size:12pt; margin:12px 0 4px }
  article,.summary,.warning,footer { margin:7px 0 }
  .summary,.warning,.case { padding:5px 8px }
  .metrics { grid-template-columns:repeat(4,1fr) }
  .metric b,.summary strong { font-size:14pt }
  .case span:last-child,.metric,.muted,footer,header { font-size:9pt }
  .scroll { overflow:visible }
  table,.snap,thead { font-size:8.5pt; white-space:normal; overflow-wrap:anywhere }
  th,td { padding:3px 4px }
  tr,.summary { break-inside:avoid }
}
"""


def _text(value):
    return escape(str(value))


def _tone(verdict):
    return {'PASS': 'pass', 'FAIL': 'fail'}.get(verdict, 'uncertain')


def _metrics(items):
    return '<div class="metrics">' + ''.join(
        f'<div class="metric">{_text(label)}<b>{_text(value)}</b></div>'
        for label, value in items
    ) + '</div>'


def render_acc(result):
    """Summarize field preservation separately from controller compatibility."""
    mask, ref = result["expected_mask"], result["reference"]
    cases, verdict = result["cases"], result["verdict"]
    rows = []
    for case in cases:
        review = ", ".join(case["reference_differences"]) or "Neither"
        values = [case[k] for k in ("acc_type", "allow_long_press", "lockout", "seen", "matched")]
        cells = "".join(f"<td>{_text(v)}</td>" for v in values)
        badge = f'<span class="badge {_tone(case["verdict"])}">{_text(case["verdict"])}</span>'
        rows.append(f'<tr>{cells}<td>{badge}</td><td class="missing">{_text(review)}</td></tr>')
    stats = _metrics([("Combinations seen", f'{sum(bool(c["seen"]) for c in cases)}/{len(cases)}'),
                      ("0x1D3 matched", result["pcm_matched"]),
                      ("0x343 observed", sum(c["seen"] for c in cases)),
                      ("0x2AA required", "Yes" if result["mirror_required"] else "No")])
    timing = ('<p>FILTER requires a capture taken while LISTENING. '
              'Trace timing alone cannot establish boot state.</p>' if result["mirror_required"] else '')
    return f"""<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>V1e ACC trace review</title><style>{_CSS}</style><main>
<header><strong>Phase 4 · V1e · Offline review</strong>{_text(result["started_utc"])}</header>
<h1>Factory ACC field preservation</h1>
<p>Recorded profile &nbsp; 0x{mask:04X} · {_text(MASK_NAMES[mask])}</p>
{timing}
<div class="summary {_tone(verdict)}"><strong>{_text(verdict)}</strong><p>{_text(result["reason"])}</p></div>
{stats}
<h2>Radar inputs and matched outputs</h2>
<p>Each match includes the original and any required mirror with its own checksum.
The lockout comes from the preceding vehicle 0x1D3. All values are raw.</p>
<div class="scroll"><table><thead><tr><th>ACC_TYPE</th><th>ALLOW_LONG_PRESS</th><th>Lockout</th>
<th>Seen</th><th>Matched</th><th>Preservation</th><th class="missing">Fields differing from reference</th>
</tr></thead><tbody>{''.join(rows)}</tbody></table></div>
<h2>Controller comparison</h2>
<p>The sunnypilot {_text(ref["revision"])} {_text(ref["path"])} reference uses
ACC_TYPE {ref["acc_type"]} and ALLOW_LONG_PRESS {ref["allow_long_press"]}.
Differences require review for the specific controller and vehicle. This check reads files only.</p>
<p class="warning">Alpha compatibility remains unverified. Retain low-speed lockout and Panda checks.
This result cannot establish button behavior, vehicle response, relay clearance or timing.</p>
<footer>Private summary · No raw frames copied<a href="result.json">Result JSON</a></footer></main></html>"""


def _stream(stream):
    source = stream['source']
    direction = {'A': 'A → B', 'B': 'B → A'}.get(source, source)
    missing = stream['missing']
    values = (len(missing), stream['duplicates'], stream['invalid'], stream['reordered'])
    errors = ''.join(f'<td class="{"issue" if n else ""}">{_text(n)}</td>' for n in values)
    row = (f'<tr><th scope="row">{_text(direction)}</th><td>{_text(stream["expected"])}</td>'
           f'<td>{_text(stream["sent"])}</td><td>{_text(stream["matched"])}</td>{errors}</tr>')
    if missing:
        counters = ', '.join(_text(i) for i in missing)
        row += f'<tr><td colspan="8" class="missing"><b>Missing counters</b> &nbsp; {counters}</td></tr>'
    return row


def _case(case):
    verdict = case['verdict']
    rows = ''.join(_stream(s) for s in case['streams'])
    if not rows:
        rows = '<tr><td colspan="8" class="missing">No stream measurements recorded.</td></tr>'
    return f"""<article>
    <div class="case"><strong>{_text(case['name'])}</strong>
      <span class="badge {_tone(verdict)}">{_text(verdict)}</span><span>{_text(case['detail'])}</span>
    </div>
    <div class="scroll"><table aria-label="{_text(case['name'])} stream counts">
    <thead><tr><th>Direction</th><th>Expected</th><th>Sent</th><th>Matched</th>
    <th>Missing</th><th>Duplicates</th><th>Invalid</th><th>Reordered</th></tr></thead>
    <tbody>{rows}</tbody></table></div></article>"""


def _startup(result):
    startup = result.get('startup')
    if not startup:
        return ''
    mask = startup['expected_mask']
    metrics = _metrics([
        ('Observed seconds', f'{startup["elapsed_s"]} / {startup["required_s"]}'),
        ('Expected revision', startup['expected_revision']),
        ('Expected mask', f'0x{mask:04X}'),
        ('Expected profile', MASK_NAMES.get(mask, 'Unknown')),
    ])
    confirmations = ''
    if 'power' in result:
        power = result['power']
        on = 'confirmed' if power['on_confirmed'] else 'unconfirmed'
        off = 'confirmed' if power['off_confirmed'] else 'unconfirmed'
        confirmations = (f'<p class="muted">Operator confirmations &nbsp; Power on {on} · Power off {off}. '
                         'Supply voltage is not measured by the app.</p>')
        if power['monitor_interrupted']:
            confirmations += '<p class="issue">Monitoring was interrupted during power-down.</p>'
    verdict = startup['verdict']
    return f"""<h2>Startup verification</h2>
    <div class="case"><span class="badge {_tone(verdict)}">{_text(verdict)}</span>
    <span>{_text(startup['detail'])}</span></div>{metrics}{confirmations}"""


def _snapshots(snapshots):
    if not snapshots:
        return '<p class="muted">No diagnostic snapshots recorded. Filter health was not verified.</p>'
    modes = {0: 'Starting', 1: 'Normal', 2: 'Passthrough', 3: 'Maintenance', 4: 'Fault'}
    rows = []
    for snap in snapshots:
        mask = snap['mask']
        mode = MASK_NAMES[mask] if MASK_MODES.get(mask) == snap['mode'] else modes.get(snap['mode'], snap['mode'])
        late = ('Yes' if snap['late_command'] else 'No') if 'late_command' in snap else '—'
        fields = (snap['revision'], snap['health_version'], mode,
                  f'0x{mask:04X}' if isinstance(mask, int) else mask,
                  snap.get('startup_selection', '—'), late, snap['uptime_ms'],
                  snap['starts'], f'0x{snap["reset_flags"]:02X}', snap['received'], snap['rx_errors'], snap['send_errors'],
                  snap['can_errors'], snap['overflows'])
        cells = ''.join(f'<td>{_text(value)}</td>' for value in fields)
        rows.append(f'<tr><th scope="row">{_text(snap["stage"])}</th>{cells}</tr>')
    return f"""<div class="scroll"><table class="snap" aria-label="Filter diagnostics">
    <thead><tr><th>Stage</th><th>Revision</th><th>Health version</th><th>Profile</th><th>Mask</th>
    <th>Startup selection</th><th>Late ACC command</th><th>Uptime (ms)</th>
    <th>Starts</th><th>Reset flags</th><th>RX</th><th>RX errors</th><th>TX errors</th><th>CAN errors</th><th>Overflow</th></tr></thead>
    <tbody>{''.join(rows)}</tbody></table></div>
    <p class="muted">Counters are cumulative within a boot. RX includes diagnostic requests.
    Overflow counts software queue events. The FILTER profile can select stock forwarding.
    This isolated plan sends no ACC commands.</p>"""


def render(result: dict) -> str:
    """Return a self-contained report with links to the two adjacent data files."""
    mode = result['mode']
    simulated = mode == 'simulate' or result['backend'] == 'simulation'
    title = 'Adapter calibration' if mode == 'calibrate' else 'CAN forwarding screen'
    warning = ('<div class="warning"><strong>SIMULATION ONLY</strong> &nbsp; Synthetic traffic. '
               'No physical filter or adapters were tested.</div>' if simulated else '')
    verdict = result['verdict']
    cases = result['cases']
    totals = _metrics([('Cases recorded', len(cases)), ('Expected frames', sum(c['expected'] for c in cases)),
                       ('Sent frames', sum(c['sent'] for c in cases)),
                       ('Matched frames', sum(c['matched'] for c in cases))])
    counts = result['counts']
    extras = _metrics([('Local echoes', counts['echo']), ('Status frames', counts['status']),
                       ('Error frames', counts['error']), ('Other traffic', counts['other'])])
    details = ''.join(_case(c) for c in cases) or '<p>No test cases recorded.</p>'
    scenario = f" · {_text(result['scenario'])}" if result.get('scenario') else ''
    return f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>{'Simulation · ' if simulated else ''}{_text(verdict)} · {title}</title>
<style>{_CSS}</style></head><body><main>
<header><strong>Phase 4 &nbsp; / &nbsp; STM32F105</strong>
<nav><a href="result.json">Result JSON</a><a href="frames.csv">Frame log CSV</a></nav></header>
{warning}<h1>{title}</h1>
<p class="muted">Started (UTC) &nbsp; {_text(result['started_utc'])} · {_text(result['backend'])}
 · {_text(result['bitrate'])} bit/s{scenario}</p>
<div class="summary {_tone(verdict)}"><strong>{_text(verdict)}</strong><p>{_text(result['reason'])}</p></div>
{totals}
{_startup(result)}
<h2>Results by direction</h2>
<p class="muted">Sent counts host submissions. A match requires reception at the opposite adapter.</p>
{details}
<h2>Additional traffic</h2>{extras}
<h2>Filter health</h2>{_snapshots(result.get('snapshots'))}
<footer>Functional screening only. This report does not verify on-wire timing or certify vehicle use.</footer>
</main></body></html>"""
