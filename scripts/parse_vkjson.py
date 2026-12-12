#!/usr/bin/env python3
"""Summarize adb `cmd gpu vkjson` for docs/device_profile.txt."""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path


def decode_api(v: float | int) -> str:
    n = int(v)
    major = (n >> 22) & 0x7F
    minor = (n >> 12) & 0x3FF
    patch = n & 0xFFF
    return f"{major}.{minor}.{patch} ({n})"


def decode_driver(v: float | int) -> str:
    n = int(v)
    return f"0x{n:08x} ({n})"


def main() -> int:
    src = Path(sys.argv[1] if len(sys.argv) > 1 else r"C:\ddda-port\peanuts-native-mali\logs\vkjson_raw.txt")
    text = src.read_text(encoding="utf-8-sig", errors="replace")
    data = json.loads(text)
    dev = data["devices"][0]
    props = dev.get("properties", {})
    limits = props.get("limits", {})

    device_name = props.get("deviceName")
    api = props.get("apiVersion")
    drv = props.get("driverVersion")
    vendor = props.get("vendorID")
    device_id = props.get("deviceID")

    print(f"deviceName: {device_name}")
    print(f"vendorID: {vendor} deviceID: {device_id}")
    print(f"apiVersion: {decode_api(api) if api is not None else None}")
    print(f"driverVersion: {decode_driver(drv) if drv is not None else None}")

    # Feature blocks that matter for MaliPeanutGPT
    interesting = [
        "VK_EXT_custom_border_color",
        "VK_EXT_map_memory_placed",
        "VK_KHR_map_memory2",
        "VK_EXT_external_memory_host",
        "VK_KHR_external_memory",
        "VK_ANDROID_external_memory_android_hardware_buffer",
        "VK_EXT_descriptor_buffer",
        "VK_KHR_buffer_device_address",
        "VK_EXT_robustness2",
        "VK_EXT_memory_budget",
    ]
    print("\n== feature / extension blocks present as object keys ==")
    for name in interesting:
        print(f"{name}: {'YES' if name in dev else 'NO'}")
        if name in dev:
            print(json.dumps(dev[name], indent=2)[:500])

    # Formats: vkjson often nests under formats array
    formats = []
    if "formats" in dev:
        formats = dev["formats"]
    elif "properties" in data:
        pass

    bc_astc = []
    for entry in formats:
        fmt = entry.get("format") if isinstance(entry, dict) else None
        if not isinstance(fmt, str):
            continue
        if "BC" in fmt or "ASTC" in fmt:
            opt = entry.get("optimalTilingFeatures", entry.get("features", 0))
            lin = entry.get("linearTilingFeatures", 0)
            bc_astc.append((fmt, opt, lin))

    print(f"\n== BC/ASTC formats reported ({len(bc_astc)}) ==")
    for fmt, opt, lin in sorted(bc_astc):
        print(f"{fmt}\toptimal={opt}\tlinear={lin}")

    # Regex fallback for formats/extensions if structure differs
    if not bc_astc:
        found = sorted(set(re.findall(r"VK_FORMAT_(?:BC|ASTC)[A-Z0-9_]+", text)))
        print("regex formats:", len(found))
        for f in found:
            print(f)

    names = sorted(set(re.findall(r'"extensionName"\s*:\s*"([^"]+)"', text)))
    print(f"\n== extensionName entries ({len(names)}) ==")
    key_ext = [n for n in names if any(x in n.lower() for x in (
        "map_memory", "border", "astc", "external_memory", "robustness",
        "descriptor_buffer", "memory_budget", "maintenance", "provoking",
        "index_type_uint8", "line_rasterization",
    ))]
    for n in key_ext:
        print(n)
    if not names:
        # object-key style dump
        vk_keys = sorted(k for k in dev if k.startswith("VK_"))
        print(f"VK_* object keys: {len(vk_keys)}")
        for k in vk_keys:
            if any(x in k.lower() for x in ("map_memory", "border", "astc", "external", "robust", "descriptor", "memory")):
                print(k)

    # useful limits
    print("\n== selected limits ==")
    for k in (
        "maxImageDimension2D", "maxFramebufferWidth", "maxFramebufferHeight",
        "maxBoundDescriptorSets", "maxPushConstantsSize", "maxMemoryAllocationCount",
        "minUniformBufferOffsetAlignment", "minStorageBufferOffsetAlignment",
        "maxComputeWorkGroupInvocations",
    ):
        if k in limits:
            print(f"{k}: {limits[k]}")

    out = Path(sys.argv[2]) if len(sys.argv) > 2 else src.with_name("vkjson_summary.txt")
    # rewrite stdout already printed; also dump compact summary file
    summary = {
        "deviceName": device_name,
        "apiVersion": decode_api(api) if api is not None else None,
        "driverVersion": decode_driver(drv) if drv is not None else None,
        "bc_astc_count": len(bc_astc),
        "bc_astc": [f for f, _, _ in sorted(bc_astc)],
        "has_map_memory_placed": "VK_EXT_map_memory_placed" in dev or "VK_EXT_map_memory_placed" in names,
        "has_custom_border_color": "VK_EXT_custom_border_color" in dev,
        "custom_border_color": dev.get("VK_EXT_custom_border_color"),
        "vk_profiles_note": "see cmd gpu vkprofiles",
    }
    out.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(f"\nwrote {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
