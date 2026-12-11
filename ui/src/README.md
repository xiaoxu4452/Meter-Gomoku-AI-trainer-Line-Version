# ui/src — calc.js 源模块

`ui/calc.js` 是**生成物**，不再手工编辑。它由本目录的模块按文件名顺序拼接而成，
运行时仍是一个整体 classic script（共享全局作用域，执行顺序与拼接顺序一致）。

## 修改方式

1. 只改 `ui/src/*.js`，按职责选文件：
   - `00-core` 常量/工具/布局调度 · `10-state` 状态 · `20-render` 棋盘绘制 · `21-marks` 标记
   - `30-engine` 引擎桥 · `40-curve` 评估曲线 · `50-history` 棋谱抽屉
   - `60~62-vision` 识图 · `70-review-analyze` 复盘分析 · `80-review` 复盘
   - `90-palette` 配色 · `91/92-settings` 设置 · `93-font` 字体页
   - `95~98` 分析/实时/后台思考/平衡点 · `99-font-prefs` 字体偏好
2. 打包时 `tools/encrypt-connect-ui.js` 会自动拼接回 `calc.js`（trainer / review 两条构建链都走它）。
3. 手动校验：

```
node tools/split-ui-js.js --check     # 确认当前 calc.js 与模块拼接一致
node tools/split-ui-js.js             # 仅用于首次拆分/重切分，会覆盖 src/
```

## 约束

- 切分点必须在顶层语句边界；拼接结果与拆分前**逐字节一致**（拆分脚本会校验 sha256）。
- 不要新增 `import` / `export`：这不是 ES module，运行时仍是单个脚本。
- 新增模块请用两位数字前缀确定顺序（如 `63-vision-d.js`），并同步 `split-ui-js.js` 的 CUTS。
