# 示例资产

## 程序化生成

`brick.png`、`tiles.png`、`metal.png`、`torus.obj`、`blip/shot/hit.wav` 与
`scripts/*.lua` 由 [`tools/gen_assets.py`](../../tools/gen_assets.py) 生成或随示例编写，
可重复执行。

## 外部素材

- `hdri/forest_slope_2k.hdr`：Poly Haven “Forest Slope”，作者 Andreas Mischok，
  CC0，<https://polyhaven.com/a/forest_slope>。
- `pbr/brass_arm.jpg`、`pbr/brass_normal.jpg`：金属 PBR 贴图，取自 CC0 资源库；
  再分发前按原下载页面确认许可与署名要求。

## 模型

`models/` 下的 glTF/GLB/FBX 由项目作者使用 Blender 生成或导出，用于格式与材质测试。
其中 Monkey 源自 Blender 内置 Suzanne；对外发行示例资产前请确认 Blender 资产条款。

## 发行

示例资产仅用于开发与测试。随游戏发行前，确认每个文件的来源与许可，必要时替换为自有
资产。Apache-2.0 许可证不覆盖这些资产。
