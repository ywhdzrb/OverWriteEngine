-- 示例脚本：由 examples/first_person 加载，演示引擎脚本绑定的核心能力。
-- 主程序把脚本立方体的实体句柄写入全局变量 script_cube。

local elapsed = 0.0

ow.onUpdate(function(dt)
    elapsed = elapsed + dt

    -- 浮空 + 自转：句柄可能因场景加载而失效，先 exists 再操作
    local handle = script_cube
    if handle and ow.scene.exists(handle) then
        local x, _, z = ow.scene.get_position(handle)
        ow.scene.set_position(handle, x, 1.4 + math.sin(elapsed * 1.8) * 0.45, z)
        ow.scene.add_yaw(handle, 70.0 * dt)
    end

    -- 脚本读取输入状态（F 同时被主程序用于播放音效）
    if ow.input.pressed("f") then
        ow.log.info("脚本收到 F：onUpdate 回调链正常")
    end
end)

ow.log.info("demo.lua 已加载")
