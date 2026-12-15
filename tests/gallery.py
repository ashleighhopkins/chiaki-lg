"""After tests/run-preview.sh and tests/features.sh, build the self-contained preview gallery."""
from pathlib import Path
from base64 import b64encode
import subprocess
import json

screens=Path('build-webos/screens')
for name in ("players","players-pin","pair-choose","pair-manual","pair-confirm","pair-code","pair-busy","pair-failed"):
 source=Path("build-webos")/(name+".bmp" if name.startswith("players") else "pairing-test/"+name[5:]+".bmp")
 subprocess.run(["sips","-s","format","png",str(source),"--out",str(screens/(name+".png"))],check=True,stdout=subprocess.DEVNULL)
sections=[('Launcher and profiles', 'home Consoles|profiles Profile selection|countdown Cancellable countdown|standby Standby|offline Unreachable console|unavailable Expired session'), ('Pair a console', 'setup-options Console setup|qr Offline QR fixture|pair-choose Discovered consoles|pair-manual Manual address|pair-confirm Confirm player|pair-code Masked link code|pair-busy Pairing|pair-failed Retry pairing|setup Import registration|address Enter address'), ('Game library', 'games Recent games|layered Layered backdrop|installed All installed games|search Search with the remote|launch Game launch|internet Internet Play consent'), ('Picture and network', 'settings Settings|hdr-auto HDR Auto|auto Auto bitrate'), ('During play', 'controls Controls|tuning Controller settings|diagnostics Quality over time|players Local players|players-pin Guest passcode|end Disconnect options|stats Statistics|auto-stats Auto bitrate and loss|hint Remote hint'), ('Connection and recovery', 'waking Waking console|connecting Connecting|pin Login passcode|retry Incorrect passcode|starting Starting stream|failed Retry after failure|disconnect Disconnected|reconnect Reconnecting')]
version=json.loads(Path('packaging/appinfo.json').read_text())['version']
out=['''<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Chiaki for LG • Mac previews</title>
<style>
*{box-sizing:border-box}body{background:#0e1621;color:white;font:17px/1.55 system-ui;margin:4vw auto;padding:0 4vw;max-width:1700px}h1{font-size:clamp(32px,5vw,68px);margin:0;letter-spacing:-.04em}h2{font-size:29px;letter-spacing:-.025em;margin:48px 0 18px}p{color:#becfdd;max-width:78ch}small{font-weight:650;color:#cddc28;letter-spacing:.12em}section{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(500px,100%),1fr));gap:26px}button{border:0;padding:0;cursor:zoom-in;color:inherit;font:inherit;text-align:left;background:none}button:focus-visible,button:hover{outline:3px solid #cddc28;outline-offset:6px;border-radius:13px}img{display:block;width:100%;border-radius:12px;box-shadow:0 0 0 1px #405262;margin-bottom:10px}dialog{max-width:99vw;max-height:100vh;border:0;padding:0;background:none;color:white;cursor:zoom-out}dialog img{max-height:92vh;object-fit:contain;margin:0}dialog::backdrop{background:#02050be8}span{color:#cddc28;margin-right:14px;font-variant-numeric:tabular-nums}</style>
<small>CHIAKI FOR LG &nbsp; / &nbsp; LOCAL BUILD {version}</small><h1>TV launcher and menus</h1>
<p>42 screenshots rendered by SDL on the Mac at 1920 × 1080. All names, consoles, game covers and stream data are synthetic. Select a screen to enlarge it. Use ← and → to browse, then Escape to close.</p>
<p>These previews use fixtures throughout. The charts illustrate the controls and sample data. They do not report measurements from either TV. The pairing screens contain fictional devices, and the QR image cannot sign you in.</p>''']
out[0]=out[0].replace('{version}',version)
i=0
for title,items in sections:
 out.append('<h2>'+title+'</h2><section>')
 for item in items.split('|'):
  i+=1
  key,label=item.split(' ',1)
  data=b64encode((screens/(key+'.png')).read_bytes()).decode()
  out.append(f'<button><img src="data:image/png;base64,{data}" alt="{label}"><span>{i:02}</span>{label}</button>')
 out.append('</section>')
assert i==42
out.append('''<dialog aria-label="Full screenshot"><img alt=""></dialog><script>
const d=document.querySelector("dialog"),buttons=[...document.querySelectorAll("button")];let pos=0;
function show(n){pos=(n+buttons.length)%buttons.length;d.firstChild.src=buttons[pos].firstChild.src;d.firstChild.alt=buttons[pos].firstChild.alt;if(!d.open)d.showModal()}
buttons.forEach((b,i)=>b.onclick=()=>show(i));d.onclick=()=>d.close();d.onkeydown=e=>{if(e.key==="ArrowRight")show(pos+1);if(e.key==="ArrowLeft")show(pos-1)}
</script></html>''')
Path('build-webos/TV-preview.html').write_text('\n'.join(out))
