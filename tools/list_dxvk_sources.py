import re
from pathlib import Path

root = Path(__file__).resolve().parents[1]
p = root / "third_party/l4d2vr/L4D2VR/l4d2vr.vcxproj"
text = p.read_text(encoding="utf-8")
files = re.findall(r'<ClCompile Include="([^"]+)"', text)
dxvk = [f.replace("..\\dxvk_new\\", "").replace("\\", "/") for f in files if "dxvk_new" in f]
print("count", len(dxvk))
(root / "tools/dxvk_sources.txt").write_text("\n".join(dxvk) + "\n", encoding="utf-8")
for f in dxvk:
    print(f)
