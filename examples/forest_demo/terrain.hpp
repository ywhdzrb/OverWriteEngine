#pragma once

// 程序化世界地形（源自作者的另一原型项目 vulkan-atelier）：中央森林谷地、北侧山脉、东侧湖泊、
// 西侧草原丘陵、南侧峡谷。高度场是纯函数，地形网格、植被散布、相机贴地共用同一套定义。

#include <glm/glm.hpp>

namespace forest_demo {

// 可漫游半径（米），世界范围 -kWorldRadius..kWorldRadius。
constexpr float kWorldRadius = 350.0f;

// 大湖水面高度。
constexpr float kLakeWaterY = -1.2f;

// 地形高度（米）。
float terrainHeight(float x, float z);

// 视觉高度：在雪区叠加 0.55m 雪层，地形网格与相机贴地用它。
float terrainHeightVisual(float x, float z);

// 坡度 0（平地）..1（垂直），用 1m 中心差分。
float terrainSlope(float x, float z);

// 生物群系权重：x=草 y=岩 z=沙 w=雪，泥土取剩余；返回前归一化。
glm::vec4 terrainBlend(float x, float z, float height);

// 已算好坡度时用这个，避免地形网格逐顶点重复求高度。
glm::vec4 terrainBlendSlope(float x, float z, float height, float slope);

// 湖泊归一化椭圆距离：<1 在湖内，1 是岸线，>1.2 完全离开湖盆。
float lakeDistance(float x, float z);

// 森林密度 0..1，供树木/灌木散布使用。
float forestDensity(float x, float z);

// 草甸密度 0..1。
float meadowDensity(float x, float z);

// 是否在湖面以下。
bool underLake(float x, float z);

}  // namespace forest_demo
