# 0.18 后续待办

## NNSpilitgen（分裂网络生成）

- 基于 0.18 的 `Dom`、`EffBoardGen` 与实验工具链设计神经网络引导的分裂采样与高效率盘面生成方案。
- 完成后视需要接入 `algo/thrp_engine/board_gen/` 与 UI 高门槛 Eff Board 生成入口。

## UI 与设置

- 胜率设置「暴力接管」补齐残局缓存内存上限（`cacheMemoryLimit`，MiB，0 不限），替换 `code/ui/web/config.js` 中当前硬编码的 `256 MiB`。
