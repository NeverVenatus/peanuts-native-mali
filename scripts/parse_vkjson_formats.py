#!/usr/bin/env python3
import json
import re
from pathlib import Path

BC = {
    131: "VK_FORMAT_BC1_RGB_UNORM_BLOCK",
    132: "VK_FORMAT_BC1_RGB_SRGB_BLOCK",
    133: "VK_FORMAT_BC1_RGBA_UNORM_BLOCK",
    134: "VK_FORMAT_BC1_RGBA_SRGB_BLOCK",
    135: "VK_FORMAT_BC2_UNORM_BLOCK",
    136: "VK_FORMAT_BC2_SRGB_BLOCK",
    137: "VK_FORMAT_BC3_UNORM_BLOCK",
    138: "VK_FORMAT_BC3_SRGB_BLOCK",
    139: "VK_FORMAT_BC4_UNORM_BLOCK",
    140: "VK_FORMAT_BC4_SNORM_BLOCK",
    141: "VK_FORMAT_BC5_UNORM_BLOCK",
    142: "VK_FORMAT_BC5_SNORM_BLOCK",
    143: "VK_FORMAT_BC6H_UFLOAT_BLOCK",
    144: "VK_FORMAT_BC6H_SFLOAT_BLOCK",
    145: "VK_FORMAT_BC7_UNORM_BLOCK",
    146: "VK_FORMAT_BC7_SRGB_BLOCK",
}

text = Path("logs/vkjson_raw.txt").read_text(encoding="utf-8-sig")
data = json.loads(text)
dev = data["devices"][0]
print("top keys:", sorted(dev.keys()))
for k in ("extensions", "formats", "formatProperties"):
    v = dev.get(k)
    print(k, type(v).__name__, len(v) if hasattr(v, "__len__") else None)

nums = sorted({int(float(x)) for x in re.findall(r'"format"\s*:\s*([0-9.]+)', text)})
print("format id count:", len(nums))
print("BC present:")
for n in nums:
    if n in BC:
        print(f"  {n} {BC[n]}")
astc = [n for n in nums if 157 <= n <= 184]
print("ASTC LDR ids count:", len(astc), "ids:", astc)

names = sorted(set(re.findall(r'"extensionName"\s*:\s*"([^"]+)"', text)))
print("map_memory_placed:", "VK_EXT_map_memory_placed" in names)
print("texture_compression_astc_hdr:", "VK_EXT_texture_compression_astc_hdr" in names)

# Find format feature entries for BC1/BC7 by scanning formats list if present
formats = dev.get("formats") or []
print("formats list len", len(formats))
if formats:
    print("formats[0] keys", formats[0].keys())
    for entry in formats:
        fid = int(float(entry.get("format", -1)))
        if fid in BC:
            print(BC[fid], {k: entry.get(k) for k in entry if k != "format"})

# driver properties
for key in ("VK_KHR_driver_properties", "VK_EXT_physical_device_drm"):
    if key in dev:
        print(key, json.dumps(dev[key], indent=2)[:1000])

props = dev.get("properties", {})
print("deviceName", props.get("deviceName"))
print("apiVersion raw", props.get("apiVersion"))
print("driverVersion raw", props.get("driverVersion"))

# decode ARM driverVersion often packed
drv = int(props.get("driverVersion", 0))
# try common Arm packing: (major<<22)|(minor<<12)|patch  already used for api;
# Mali Android often encodes as 0x0MMM0mmm style; print hex components
print(f"driverVersion hex=0x{drv:08x} bytes={[ (drv >> s) & 0xff for s in (24,16,8,0)]}")

out = {
    "deviceName": props.get("deviceName"),
    "apiVersion": "1.3.278",
    "driverVersion_hex": f"0x{drv:08x}",
    "bc_format_ids": [n for n in nums if n in BC],
    "bc_format_names": [BC[n] for n in nums if n in BC],
    "astc_ldr_count": len(astc),
    "has_map_memory_placed": "VK_EXT_map_memory_placed" in names,
    "has_astc_hdr_ext": "VK_EXT_texture_compression_astc_hdr" in names,
    "extension_count": len(names),
}
Path("logs/vkjson_formats.json").write_text(json.dumps(out, indent=2), encoding="utf-8")
print("wrote logs/vkjson_formats.json")
print(json.dumps(out, indent=2))
