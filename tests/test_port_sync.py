"""Port sync of 2026-11-24, all three engines: the Vulkan driver loader, DXT blocks on drivers with
BC1-3, no shader bytecode translator in the normal APK engine, the launcher's native crash journal."""
import json
import re
import struct
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "android/render"


def text(path):
    return (ROOT / path).read_text(encoding="utf-8")


class VulkanDriverTest(unittest.TestCase):
    def test_backend_calls_only_the_chosen_drivers_functions(self):
        api, backend = text("android/render/h5r_vk_api.h"), text("android/render/h5r_vulkan.c")
        self.assertIn("#define VK_NO_PROTOTYPES 1", api)
        self.assertLess(backend.index('#include "h5r_vk_api.h"'), backend.index('#include "h5r_internal.h"'))
        listed = set(re.findall(r"^    X\((\w+)\)", api, flags=re.M)) | {"CreateInstance"}
        defined = set(re.findall(r"^#define vk(\w+) h5r_vk\.\1$", api, flags=re.M))
        self.assertEqual(listed, defined)
        used = set(re.findall(r"\bvk([A-Z]\w*)\s*\(", re.sub(r'"[^"\n]*"', '""', backend)))
        self.assertFalse(used - defined, "Vulkan functions the dispatch table lacks")
        # The required dispatch table still has only core 1.0 and WSI functions.
        newer = {name for name in defined if name.endswith("2") or name.endswith("2KHR")}
        self.assertFalse(newer)
        loader = text("android/render/h5r_vk_loader.c")
        self.assertIn("port_open_system_vulkan()", loader)
        self.assertIn("port_open_vulkan_driver(driver_dir, name, error, size)", loader)
        self.assertIn("port_vulkan_driver_mapped(driver_path)", loader)      # the Mesa driver really is the one mapped
        self.assertIn("H5R_VK_INSTANCE_FUNCTIONS(H5R_VK_LOAD)", loader)
        self.assertIn("H5R_VK_DEVICE_FUNCTIONS(H5R_VK_LOAD)", loader)
        # A Mesa driver that is not active fails the start: the system driver never replaces it silently.
        init = backend[backend.index("static int vk_init(h5r_device *d)"):]
        # 2026-11-24: the start failure names its cause for the launcher's renderer failure record (h5r_journal.c).
        self.assertIn("if (!h5r_vk_driver_active(V.instance, V.phys, &V.props, instance_api)) {\n"
                      "        h5r_start_error(\"the %s driver is not active (device %s)\", h5r_vk_driver_name(), V.props.deviceName);\n"
                      "        return 0;", init.replace("\r\n", "\n"))
        self.assertNotIn("supports Vulkan %u.%u only", backend)
        self.assertIn("instance_api >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;", init)
        self.assertIn("if (di.pNext) V.create_render_pass2 = (PFN_vkCreateRenderPass2)vkGetDeviceProcAddr", init)
        self.assertIn('core12 ? "vkCreateRenderPass2" : "vkCreateRenderPass2KHR"', init)

    def test_java_installs_the_set_and_names_the_driver(self):
        drivers = text("android/app/src/org/homm5/port/VulkanDrivers.java")
        self.assertIn('TURNIP = "vulkan-turnip", PANVK = "vulkan-panvk"', drivers)
        self.assertIn('TURNIP_DRIVER = "libh5turnip.so", PANVK_DRIVER = "libvulkan_panfrost.so"', drivers)
        spec = json.loads(text("android/port.json"))
        modes = {m["id"]: m for m in spec["renderers"]["modes"]}
        self.assertEqual(modes["vulkan-turnip"]["driver"], "libh5turnip.so")
        self.assertEqual(modes["vulkan-panvk"]["driver"], "libvulkan_panfrost.so")
        self.assertIn('#define H5R_TURNIP_DRIVER "libh5turnip.so"', text("android/render/h5r_vk_loader.c"))
        host = text("android/render/h5r_host.c")
        self.assertIn("Java_org_homm5_port_GameActivity_nativeVulkanDriver", host)
        hooks = text("android/app/src/org/homm5/port/LauncherHooks.java")
        for call in ("VulkanDrivers.packed(context)", "VulkanDrivers.forCheck(context, libraries)", "VulkanDrivers.checked(context, folder)"):
            self.assertIn(call, hooks)

    def test_shader_libraries_are_spirv_1_0(self):
        # Each engine's library, when it is built: every SPIR-V module starts with the magic and version 1.0.
        self.assertIn('"--target-env=vulkan1.0"', text("tools/build_shaderlib.py"))
        import sys
        sys.path.insert(0, str(ROOT / "tools"))
        from editions import generated_root
        for edition, name in (("toe", "h5r_shaderlib.bin"), ("vanilla", "h5r_shaderlib-vanilla.bin"), ("hof", "h5r_shaderlib-hof.bin")):
            path = generated_root(edition, ROOT) / "shaders" / name
            if not path.is_file():
                self.skipTest("shader library not built: " + name)
            data = path.read_bytes()
            versions = set()
            at = data.find(struct.pack("<I", 0x07230203))
            while at >= 0:
                if at % 4 == 0:
                    versions.add(struct.unpack_from("<I", data, at + 4)[0])
                at = data.find(struct.pack("<I", 0x07230203), at + 4)
            self.assertEqual(versions, {0x00010000}, name)


class TextureTest(unittest.TestCase):
    def test_dxt_blocks_go_to_a_driver_with_bc(self):
        internal, fmt = text("android/render/h5r_internal.h"), text("android/render/h5r_format.c")
        self.assertIn("H5R_GPU_BC1, H5R_GPU_BC2, H5R_GPU_BC3,", internal)
        names = re.search(r"names\[H5R_GPU_COUNT\] = \{(.*?)\};", fmt, flags=re.S).group(1)
        enum = re.search(r"enum h5r_gpu_format \{(.*?)H5R_GPU_COUNT", internal, flags=re.S).group(1)
        self.assertEqual(len(re.findall(r'"[^"]+"', names)), len(re.findall(r"H5R_GPU_\w+", enum)))
        describe = fmt[fmt.index("int h5r_image_describe("):]
        # DXT1 -> BC1, DXT2/3 -> BC2, DXT4/5 -> BC3 (premultiplied colours are the same blocks); never for
        # volumes, render targets or generated mip chains, and never over the converted cache's blocks.
        # Without BC the same images are ETC2 RGBA, and only when the base level is 4x4-aligned.
        self.assertIn("if (kind != H5R_TEX_3D && !img->render_target && !img->autogen &&", describe)
        self.assertIn("(img->width & 3) == 0 && (img->height & 3) == 0 &&", describe)
        self.assertIn("f->conv == CONV_DXT1 ? H5R_GPU_BC1 : f->conv == CONV_DXT3 ? H5R_GPU_BC2 : H5R_GPU_BC3;", describe)
        self.assertIn("else if (h5r_dxt_etc2)", describe)
        self.assertIn("img->gpu = H5R_GPU_ETC2_RGBA;", describe)
        self.assertLess(describe.index("if (native) {"), describe.index("h5r_bc_direct"))
        self.assertLess(describe.index("if (h5r_bc_direct)"), describe.index("h5r_dxt_etc2"))
        table = text("android/host/d3d9_format.c")
        for fourcc, conv in (("'D','X','T','1'", "CONV_DXT1"), ("'D','X','T','2'", "CONV_DXT3"), ("'D','X','T','3'", "CONV_DXT3"),
                             ("'D','X','T','4'", "CONV_DXT5"), ("'D','X','T','5'", "CONV_DXT5")):
            self.assertRegex(table, r"\{FOURCC\(" + re.escape(fourcc) + r"\), \d+, \d+,\s+GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, " + conv + r", \{R, G, B, A\}")
        self.assertIn("case H5R_GPU_BC1: *bw = *bh = 4; *bytes = 8; return 1;", fmt)
        self.assertIn("case H5R_GPU_BC2: case H5R_GPU_BC3: *bw = *bh = 4; *bytes = 16; return 1;", fmt)
        vulkan, gles = text("android/render/h5r_vulkan.c"), text("android/render/h5r_gles.c")
        self.assertIn("case H5R_GPU_BC1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;", vulkan)
        self.assertIn("case H5R_GPU_BC2: return VK_FORMAT_BC2_UNORM_BLOCK;", vulkan)
        self.assertIn("case H5R_GPU_BC3: return VK_FORMAT_BC3_UNORM_BLOCK;", vulkan)
        self.assertIn("want.textureCompressionBC = have.textureCompressionBC;", vulkan)
        self.assertIn("return port_vulkan_samples(fp);", vulkan)             # the launcher probe's own test of a format
        self.assertIn("case H5R_GPU_BC1: *internal = 0x83F1", gles)
        self.assertIn("case H5R_GPU_BC2: *internal = 0x83F2", gles)
        self.assertIn("case H5R_GPU_BC3: *internal = 0x83F3", gles)
        self.assertIn('G.has_s3tc = has_ext("GL_EXT_texture_compression_s3tc");', gles)
        rows = text("android/render/h5r_objects.c")
        rows = rows[rows.index("static const void *gpu_rows("):]
        etc_at = rows.index("h5r_store_etc2_rgba(")
        block_at = rows.index("if (!img->native && h5r_gpu_block(img->gpu, &bw, &bh, &bb)) {")
        # Transcode DXT to ETC2 before the block passthrough. The generic decode stays after it,
        # so a BC image is still uploaded as the game's blocks.
        self.assertLess(etc_at, block_at)
        self.assertLess(block_at, rows.index("d3d_format_convert(", block_at))
        self.assertIn("reference/etcpak/ProcessRGB.cpp", text("tools/build_android.py"))
        self.assertIn('"-std=c++17"', text("tools/build_android.py"))

    def test_launcher_states_the_formats_of_each_edition(self):
        spec = json.loads(text("android/port.json"))
        formats = {d["id"]: d["textureFormats"] for d in spec["distributions"]}
        self.assertEqual(formats, {"toe": ["DXT1", "DXT3", "DXT4", "DXT5"], "hof": ["DXT1", "DXT3", "DXT4"],
                                   "vanilla": ["DXT1", "DXT3", "DXT4"]})
        textures = spec["textures"]
        self.assertEqual(textures["etc2Formats"], ["ETC2_RGB", "ETC2_RGBA"])
        self.assertEqual(textures["astcFormats"], ["ASTC_4x4", "ASTC_5x5", "ASTC_6x6"])
        self.assertTrue(textures["hint"]["en"] and textures["hint"]["ru"])


class ShaderTest(unittest.TestCase):
    def test_normal_engine_has_no_bytecode_translator(self):
        build = text("tools/build_android.py")
        self.assertIn('DEVICE_TRANSLATOR = ("h5r_translate.c",)', build)
        self.assertIn("for name in (MOJO_SOURCES if SHADER_MODS or not args.shared else []):", build)
        self.assertIn('render_flags.append("-DH5R_DEVICE_TRANSLATOR")', build)
        self.assertIn('("shadermods", args.shader_mods)', build)             # its own output folder
        apk = text("tools/build_game_apk.py")
        self.assertIn('("--shader-mods", "shadermods", args.shader_mods)', apk)
        self.assertIn("will not use the translator-free library", apk)
        library = text("android/render/h5r_shaderlib.c")
        code = re.sub(r"/\*.*?\*/", "", library, flags=re.S)
        depth, guarded = 0, True
        for line in code.splitlines():
            if line.startswith("#ifdef H5R_DEVICE_TRANSLATOR"):
                depth += 1
            elif line.startswith("#endif") or line.startswith("#else"):
                depth = max(0, depth - 1)
            elif re.search(r"h5r_translat|runtime_entry\(|rt_shaders|rt_lock", line) and not depth:
                guarded = False
        self.assertTrue(guarded, "the device-side translator is used outside H5R_DEVICE_TRANSLATOR")
        apk = text("tools/build_game_apk.py")
        self.assertIn('DXVK_ONLY = {"libdxvk_d3d9.so", "libh5dxvk.so", "dxvk.txt", "mingw-w64-directx-headers.txt"}', apk)


class CrashJournalTest(unittest.TestCase):
    def test_signal_and_first_frame_reach_the_launchers_journal(self):
        journal, core = text("android/render/h5r_journal.c"), text("android/host/core.c")
        self.assertIn('#include "replacements/crash_marker.h"', journal)
        self.assertIn("port_crash_marker_signal(journal, signo);", journal)
        self.assertIn("port_crash_marker_present(journal)", journal)
        handler = core[core.index("static void on_signal("):core.index("void void_install_fault_handlers(void)")]
        # First in the handler: one pwrite, before the log and the dump that may fault again.
        self.assertLess(handler.index("void_crash_journal_signal(signo)"), handler.index("void_log("))
        self.assertIn("sigaction(signo, previous, NULL);", handler)           # the handler before ours still runs
        install = core[core.index("void void_install_fault_handlers(void)"):]
        self.assertIn("if (void_crash_journal_open) void_crash_journal_open();", install)
        present = text("android/render/h5r_device.c")
        self.assertIn("    d->be->present(d);\n    h5r_present_hold = 0;\n    h5r_journal_present();", present.replace("\r\n", "\n"))


if __name__ == "__main__":
    unittest.main()
