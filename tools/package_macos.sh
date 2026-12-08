#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# 打一个可拷走即用的 macOS 发布目录：
#   sbp / sbp-gui + 所需的 OpenEXR 动态库 + 示例素材 + 启动脚本 + 说明
#
#   ./tools/package_macos.sh                # 使用 out/build/macos-release
#   PRESET=macos-debug ./tools/package_macos.sh
#
# 产物在 out/dist/ShaderBallPreview-<version>-macos-<arch>/ 与同名 .zip。
set -euo pipefail

cd "$(dirname "$0")/.."

PRESET="${PRESET:-macos-release}"
BUILD="out/build/${PRESET}"
BIN="${BUILD}/bin"

if [[ ! -x "${BIN}/sbp" ]]; then
    echo "error: ${BIN}/sbp 不存在，先执行：" >&2
    echo "  cmake --preset ${PRESET} && cmake --build --preset ${PRESET}" >&2
    exit 1
fi

VERSION=$(./"${BIN}/sbp" version | awk '{print $2}')
ARCH=$(uname -m)
NAME="ShaderBallPreview-${VERSION}-macos-${ARCH}"
DIST="out/dist/${NAME}"
ZIP="out/dist/${NAME}.zip"

echo "== 打包 ${NAME} =="
rm -rf "${DIST}"
mkdir -p "${DIST}/lib"

# ------------------------------------------------------------------ 可执行体
copy_binary() {
    local src="$1" dst="$2"
    cp "${src}" "${dst}"
    strip -x "${dst}"
    chmod u+w "${dst}"
}
copy_binary "${BIN}/sbp" "${DIST}/sbp"
if [[ -x "${BIN}/sbp-gui" ]]; then
    copy_binary "${BIN}/sbp-gui" "${DIST}/sbp-gui"
else
    echo "warn: 未找到 sbp-gui（SBP_BUILD_GUI=OFF？），只打包 CLI" >&2
fi

# ------------------------------------------------------------------ 动态库闭包
# OpenEXR 由 CMake 的 LC_RPATH 指向本地 out/deps；把闭包里的库一起带走，
# 再把依赖改写成 @executable_path/lib，脱离本机目录也能运行。
LIB_SEARCH=$(otool -l "${BIN}/sbp" | awk '/LC_RPATH/{getline; if ($1=="path") print $2}' | head -1)
if [[ -z "${LIB_SEARCH}" || ! -d "${LIB_SEARCH}" ]]; then
    LIB_SEARCH="${PWD}/out/deps/openexr/lib"
fi

collect_rpath_deps() {
    # $@ = files whose @rpath dependencies should be listed
    otool -L "$@" 2>/dev/null | awk '/@rpath\//{print $1}' | sed 's|@rpath/||' | sort -u
}

if [[ -d "${LIB_SEARCH}" ]]; then
    pending=$(collect_rpath_deps "${DIST}/sbp")
    [[ -x "${DIST}/sbp-gui" ]] && pending="${pending}"$'\n'"$(collect_rpath_deps "${DIST}/sbp-gui")"
    pending=$(printf '%s\n' "${pending}" | sort -u | sed '/^$/d')

    copied=""
    while [[ -n "${pending}" ]]; do
        lib=$(printf '%s\n' "${pending}" | head -1)
        pending=$(printf '%s\n' "${pending}" | tail -n +2)
        if [[ -n "${copied}" ]] && printf '%s\n' "${copied}" | grep -qx "${lib}"; then
            continue
        fi
        if [[ ! -f "${LIB_SEARCH}/${lib}" ]]; then
            echo "error: 找不到动态库 ${LIB_SEARCH}/${lib}" >&2
            exit 1
        fi
        cp "${LIB_SEARCH}/${lib}" "${DIST}/lib/${lib}"
        chmod u+w "${DIST}/lib/${lib}"
        copied="${copied}"$'\n'"${lib}"
        nested=$(collect_rpath_deps "${DIST}/lib/${lib}")
        if [[ -n "${nested}" ]]; then
            pending=$(printf '%s\n%s\n' "${pending}" "${nested}" | sort -u | sed '/^$/d')
        fi
    done

    echo "-- 动态库："
    printf '   %s\n' $(ls "${DIST}/lib")

    # 可执行体 -> @executable_path/lib/…
    for exe in "${DIST}/sbp" "${DIST}/sbp-gui"; do
        [[ -x "${exe}" ]] || continue
        while read -r lib; do
            [[ -n "${lib}" ]] || continue
            install_name_tool -change "@rpath/${lib}" "@executable_path/lib/${lib}" "${exe}" 2>/dev/null || true
        done < <(collect_rpath_deps "${exe}")
        install_name_tool -add_rpath "@executable_path/lib" "${exe}" 2>/dev/null || true
    done

    # 库之间 -> @loader_path/…
    for lib_path in "${DIST}"/lib/*.dylib; do
        [[ -f "${lib_path}" ]] || continue
        while read -r dep; do
            [[ -n "${dep}" ]] || continue
            install_name_tool -change "@rpath/${dep}" "@loader_path/${dep}" "${lib_path}" 2>/dev/null || true
        done < <(collect_rpath_deps "${lib_path}")
        install_name_tool -id "@rpath/$(basename "${lib_path}")" "${lib_path}" 2>/dev/null || true
    done

    # 改动 install name 会让原签名失效；Apple Silicon 必须重新做 ad-hoc 签名。
    for file in "${DIST}/sbp" "${DIST}/sbp-gui" "${DIST}"/lib/*.dylib; do
        [[ -e "${file}" ]] || continue
        codesign --force --sign - "${file}" >/dev/null 2>&1 || \
            echo "warn: 无法签名 ${file}（可能仍可运行）" >&2
    done
else
    echo "-- 未找到 OpenEXR 目录（${LIB_SEARCH}），按无外部依赖打包"
fi

# ------------------------------------------------------------------ 示例素材
SAMPLE_SRC="examples/plank_flooring_04/textures"
SAMPLE_DST="${DIST}/Samples/plank_flooring_04/textures"
if [[ -d "${SAMPLE_SRC}" ]]; then
    mkdir -p "${SAMPLE_DST}"
    cp "${SAMPLE_SRC}"/*.jpg "${SAMPLE_SRC}"/*.exr "${SAMPLE_SRC}"/*.png "${SAMPLE_SRC}"/*.json "${SAMPLE_DST}/" 2>/dev/null || true
fi

# ------------------------------------------------------------------ 环境贴图
if [[ -d assets/envmaps ]]; then
    mkdir -p "${DIST}/envmaps"
    cp assets/envmaps/*.hdr assets/envmaps/*.exr assets/envmaps/*.png "${DIST}/envmaps/" 2>/dev/null || true
fi

# ------------------------------------------------------------------ 预设
if [[ -d presets ]]; then
    mkdir -p "${DIST}/Presets"
    cp presets/*.json "${DIST}/Presets/" 2>/dev/null || true
fi

# ------------------------------------------------------------------ 启动脚本 + 说明
cat > "${DIST}/启动编辑器.command" <<'LAUNCH'
#!/bin/sh
# 双击本文件打开图形编辑器；也可以在终端里执行 ./启动编辑器.command [参数]
cd "$(dirname "$0")" || exit 1
exec ./sbp-gui "$@"
LAUNCH
chmod +x "${DIST}/启动编辑器.command"

cat > "${DIST}/使用说明.txt" <<TXT
ShaderBallPreview ${VERSION}（macOS ${ARCH}）

一、图形编辑器（推荐先试）
  双击「启动编辑器.command」；或终端执行：
      ./sbp-gui
  默认会载入随包附带的 Samples/plank_flooring_04。
  拖动左侧滑杆即时预览（640px 草稿），松手约 0.3 秒出全质量图。

二、命令行
  ./sbp version                      查看版本与构建信息
  ./sbp backends                     列出可用后端（期望 metal / cpu）
  ./sbp render Samples/plank_flooring_04 --out preview.png --width 512 --spp 16
  ./sbp batch  Samples --out renders --width 512 --workers 4 --json
  ./sbp presets                      列出可用预设（Presets/ 与用户目录）
  ./sbp render Samples/plank_flooring_04 --preset "Studio soft" --out soft.png
  ./sbp --help                       全部参数

三、可以试这些
  ./sbp render Samples/plank_flooring_04 --bg transparent --out alpha.png
  ./sbp render Samples/plank_flooring_04 --bg solid --bg-color F2F2F2 --out solid.png
  ./sbp render Samples/plank_flooring_04 --key-azimuth 120 --key-intensity 3 --out key.png
  ./sbp render Samples/plank_flooring_04 --preset "Catalogue flat" --out flat.png
  SBP_DISABLE_GPU=1 ./sbp render Samples/plank_flooring_04 --out cpu.png --json

四、预设（把满意的效果存下来复用 / 发给别人）
  编辑器左侧「预设（外观）」：调好参数后「保存」写入
      ~/Library/Application Support/ShaderBallPreview/presets/<名称>.json
  「导出…」得到一个 JSON 文件，别人「导入…」即可复现同一效果；
  「目录」直接打开预设目录。随包 Presets/ 里有两个内置预设（Studio soft / Catalogue flat）。
  想跟着贴图走：把文件命名为 preset.json 放进贴图目录，扫描该目录时自动套用。
  命令行同样可用：./sbp presets 列出，./sbp render <目录> --preset "名字" 渲染。

五、说明
  - 本包已把所需的 OpenEXR 动态库放在 lib/，拷到别的 Mac 也能直接运行；
    首次打开若被 Gatekeeper 拦截，右键 → 打开，或执行：
        xattr -dr com.apple.quarantine /path/to/本目录
  - 需要 macOS 13+ 与 Metal 显卡（无 Metal 时自动降级 CPU）。
  - --spp 是目标值，实际按 1/4/9/16…64 网格量化，--json 里的 stats.samples 是真实采样数。
TXT

# ------------------------------------------------------------------ 自检
echo "-- 自检 --"
"${DIST}/sbp" version
TMP_IMG=$(mktemp /tmp/sbp_pkg_XXXXXX).png
"${DIST}/sbp" render "${DIST}/Samples/plank_flooring_04" --width 128 --height 128 --spp 4 \
    --out "${TMP_IMG}" --json \
    | python3 -c 'import json,sys; s=json.load(sys.stdin)["stats"]; print("   render ok: backend=%s %.1f ms" % (s["backend"], s["gpu_ms"]))' 
rm -f "${TMP_IMG}"

if [[ -x "${DIST}/sbp-gui" ]]; then
    SBP_PKG_SHOT=$(mktemp /tmp/sbp_pkg_gui_XXXXXX).png
    if \
       "${DIST}/sbp-gui" --capture "${SBP_PKG_SHOT}" --frames 40 >/dev/null 2>&1; then
        echo "   gui ok: ${SBP_PKG_SHOT}（离屏截图成功）"
        rm -f "${SBP_PKG_SHOT}"
    else
        echo "   gui: 离屏截图失败（无 GUI 会话时正常），二进制已打包" >&2
        rm -f "${SBP_PKG_SHOT:-}"
    fi
fi

# ------------------------------------------------------------------ 归档
echo "-- 归档 --"
rm -f "${ZIP}"
( cd out/dist && ditto -c -k --sequesterRsrc --keepParent "${NAME}" "${NAME}.zip" )

echo
echo "目录：${DIST}"
echo "压缩包：${ZIP}"
du -sh "${DIST}" "${ZIP}"
