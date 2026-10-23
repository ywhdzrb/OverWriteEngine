-- 射击场装饰脚本：旋转警示灯、F 键提示。
-- 主程序把警示灯实体句柄写入全局变量 warning_lamp。

local elapsed = 0.0

ow.onUpdate(function(dt)
    elapsed = elapsed + dt
    if warning_lamp and ow.scene.exists(warning_lamp) then
        ow.scene.add_yaw(warning_lamp, 45.0 * dt)
    end

    if ow.input.pressed("f") then
        ow.log.info("提示：左键发射重球，撞倒 6 个瓶子；R 重置；F1 调试面板")
    end
end)

ow.log.info("shooter.lua 已加载：警示灯由 Lua 驱动")
