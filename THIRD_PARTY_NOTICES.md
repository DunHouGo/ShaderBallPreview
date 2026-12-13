# Third-party notices

ShaderBallPreview's [MIT license](LICENSE) covers first-party code. Vendored
dependencies and bundled assets keep their own terms.

| Component | License and location in the portable ZIP |
| --- | --- |
| Dear ImGui | MIT, `licenses/imgui.txt` |
| libwebp | BSD-3-Clause, `licenses/libwebp.txt` and the [upstream patent grant](https://chromium.googlesource.com/webm/libwebp/+/refs/tags/v1.3.2/PATENTS) |
| miniz | MIT, `licenses/miniz.txt` |
| nlohmann/json | MIT, `licenses/json.hpp` |
| stb_image and stb_image_write | MIT or public domain, `licenses/stb_image.h` and `licenses/stb_image_write.h` |
| TinyEXR | BSD-3-Clause and additional notices, `licenses/tinyexr.h` |

The [vendored sources](https://github.com/DunHouGo/ShaderBallPreview/tree/main/third_party)
contain the original notices. Portable ZIPs omit optional OpenEXR and Imath.
If redistributing a build linked to those
libraries, include the notices for the exact versions being redistributed.

## Assets

- [Plank Flooring 04](https://polyhaven.com/a/plank_flooring_04) textures and glTF assets: Poly Haven, CC0.
- [Brown Photostudio 06](https://polyhaven.com/a/brown_photostudio_06) HDRI: Poly Haven, CC0.
- [make_studio_env.py](https://github.com/DunHouGo/ShaderBallPreview/blob/main/tools/make_studio_env.py) generated `assets/envmaps/studio_equirect.png`.
