// ---- Review and analyze (?rva=1): standalone review board + per-move engine analysis ----
var RVA_PREF_KEY = 'gbcalc.rva.prefs.v1';
var RVA = { mode: 'both', chart: 'bar', secs: 5, from: 1, show: 'win', label: true,
            showNum: true, res: {}, pos: {}, run: false, stop: false, geo: null,
            everRan: false, lastCompleted: false, doneN: 0, autoTimer: 0, scrollN: 0,
            hover: 0, hoverPart: '', hoverSeries: '', _hoverKey: '',
            anaOpen: false, statusText: '在棋盘上落子，然后点「开始分析」', uiLang: '',
            vA: 0, vB: 0, anaMs: 0, runStart: 0, chartWin: false, indep: false, indepAuto: false,
            logOn: true, codeOn: true, coordOn: true, hoverText: '', statusTimer: 0 };

var RVA_I18N = {
  zh: {
    title: '复盘分析', count: '手数（黑 {b} 子　白 {w} 子）',
    mode: '分析对象', both: '黑白', black: '只黑', white: '只白',
    chart: '图表', bar: '柱状图', line: '曲线',
    secs: '分析时长', from: '起始手数', secsUnit: 's', fromUnit: '手',
    secsTtl: '每步棋分析时长 0.2~100 秒（支持一位小数）', fromTtl: '从第几手开始分析（跳过定式）',
    showNum: '显示手数', labels: '棋子标注', more: '其他设置',
    showNumTtl: '开：手数在上半圆、胜率/分数在下半圆；关：只显示胜率和分数',
    labelTtl: '在棋子上标出胜率 / 评估',
    show: '显示', win: '胜率', eval: '评估',
    rule: '规则', ruleFree: '无禁手', ruleLong: '长连不赢', ruleRenju: '有禁手',
    ruleTtl: '引擎 / 棋盘使用的规则；切换后需要重新分析',
    detach: '独立窗口', detachTtl: '在独立窗口中只显示图表（可调整大小）', detachOpening: '正在打开独立图表窗口…', detachFail: '独立图表窗口打开失败',
    q_best: '好棋', q_good: '一般', q_inacc: '疑问手', q_mistake: '失误',
    q_blunder: '恶手', q_severe: '严重恶手', q_losing: '败着',
    logQuality: '问题手 第 {i} 手 {c} · {q} · 损失 {loss}% · 最佳 {bx}',
    statusAnalyzed: '已分析到第 {k} 手 / 总手数 {n}',
    statusNoMoves: '没有对局 · 总手数 0',
    statusTime: '已用分析时间 {u} / 预计共 {t}',
    statusTimeDone: '已用分析时间 {u} / 共分析时间 {t}',
    statusDoneLine: '分析完成',
    statusRunLine: '正在分析…',
    statusDoneShort: '分析完成',
    statusStoppedShort: '已暂停分析',
    statusIdleLine: '在棋盘上落子，然后点「开始分析」',
    rangeInfo: '第 {a}–{b} 手 / 共 {n} 手（最多 50 手）',
    rangeTtl: '拖动两端圆环：向外拉更密集（最多 50 手），向内拉更松散；拖动中间可平移窗口',
    ruleChanged: '规则已切换，分析缓存已清空：请重新分析',
    run: '开始分析', stop: '停止分析', stopping: '正在停止…', resume: '继续分析',
    calc: '计算评估', calcClose: '关闭评估', clear: '清除分析',
    export: '生成分析报告', exportTtl: '生成 Word 分析报告（每次弹出保存路径）',
    exportEmpty: '棋盘为空：先摆出局面再生成分析报告',
    exporting: '正在生成分析报告…',
    exportOk: '分析报告已保存：{p}',
    exportFail: '导出已取消或保存失败',
    prev: '上一步', next: '下一步', first: '首步', last: '尾步',
    prev5: '前移动 5 步', next5: '后移动 5 步', restart: '新建一局',
    batch: '历史与批量', batchCancel: '取消历史与批量',
    batchStart: '批量分析', batchPause: '暂停分析', batchResume: '继续分析',
    indep: '独立板块', indepCancel: '取消独立板块', histTitle: '历史与批量分析',
    bpImport: '导入', bpHistory: '历史', bpBack: '返回', bpFile: '文件', bpCode: '代码',
    bpCodeClose: '关闭代码', bpLoad: '加载', bpPaste: '粘贴', bpSelAll: '全选', bpExport: '导出', bpDelete: '删除',
    bpExportAll: '全部导出', bpDelOne: '删除选中条目', bpDelAll: '全部删除（含组）', bpAllRemoved: '已删除全部条目与分组',
    bpDblRename: '双击重命名', bpMoves: '{n} 手',
    bpEmpty: '还没有局面：用「文件」导入 txt/tsv/csv/json，或点「代码」输入。',
    bpRename: '重命名', bpReport: '生成分析报告', bpCopy: '复制 (Ctrl+C)',
    bpLoadBoard: '载入棋盘', bpReportOff: '还没有分析：先分析这盘棋，才能生成分析报告',
    bpAnalyzing: '正在分析：{name}', bpPaused: '已暂停，可继续分析', bpDone: '批量分析完成',
    bpPausing: '正在暂停…', bpListEmpty: '列表为空', bpPauseSingle: '已暂停批量分析，当前局面单独分析',
    bpImportBad: '导入失败：格式有误', bpTooManyImport: '局面代码数量过多，单次最多 50000 个，不能导入',
    bpImported: '已导入 {n} 个局面', bpImportedBad: '已导入 {n} 个局面；{b} 个文件格式有误',
    bpSelectExport: '请先选中要导出的条目', bpSelectDelete: '请先选中要删除的条目',
    bpDeleted: '已删除 {n} 个条目', bpCopied: '已复制 {n} 个条目', bpCleared: '已清除列表',
    bpLoadingHist: '正在读取历史：{name}', bpHistDeleteReq: '已请求删除 {n} 个历史文件',
    bpSelectHist: '请先选择历史条目', bpHistLoaded: '已载入历史：{name}',
    bpHistBad: '历史文件格式有误：{name}', bpHistDeleted: '已删除历史文件',
    bpExporting: '正在导出 {n} 个已分析局面…', bpExported: '已导出：{name}',
    bpHistSaveFail: '历史保存失败：{name}', bpCsvSaved: 'CSV 已保存',
    bpClipFail: '无法读取剪贴板，请重试', bpClipNo: '当前环境不支持剪贴板读取',
    bpCodeBad: '局面代码无效', bpCodeSplit: '已按空格/换行分成 {n} 块，按「加载」加入列表',
    bpNoAnalyzed: '没有已分析的条目', bpAdded: '已加入 {n} 个局面', bpSavedPrev: '已保存上一局：{name}',
    bpAnalyzedTag: '已分析', bpPendingTag: '未分析',
    bpSrc: '来源', bpSrcAll: '全部来源', bpSrcTrainer: '训练器', bpSrcReview: '复盘器', bpSrcCode: '导入',
    bpJson: '导出JSON', bpJsonSel: '导出选中JSON', bpJsonGroup: '导出整组JSON', bpJsonDone: '已导出 JSON：{name}',
    bpGrpNew: '新建组', bpGrpEdit: '修改分组', bpGrpCheck: '完成分组', bpGrpCancel: '取消',
    bpGrpName: '分组名称', bpGrpAddRow: '添加导入栏', bpGrpImport: '导入', bpGrpSel: '选中整组',
    bpGrpDel: '删除当前访问的组（含局面）', bpGrpDelNone: '请先访问一个组',
    bpGrpDissolve: '解散分组（保留局面）', bpGrpFold: '折叠/展开组',
    bpGrpDissolved: '已解散分组：{name}', bpGrpRemoved: '已删除分组：{name}', bpGrpHintR: '右键组名可操作',
    bpGrpCsv: '导出整组CSV', bpGrpHint: '点击此框后，新建一局会保存进该分组；右键组名可操作',
    bpPen: '编辑', bpPenOn: '编辑状态「{name}」：可双击改名、导入局面', bpPenOff: '退出编辑状态',
    bpGrpDefault: '默认组', bpMoveGrp: '移动到组', bpGrpRenamed: '分组已改名：{name}',
    bpDragJson: '已拖出导出 JSON：{name}', bpMovedGrp: '已移动 {n} 个局面到「{name}」',
    bpTime: '时间', bpFileGroup: '文件',
    bpTrainerHist: '训练器历史', bpTrainerHistTtl: '只看训练器保存的棋谱（Trainer-…）',
    bpTrainerEmpty: '训练器历史为空：训练器里点「保存局面」后会映射到这里。',
    bpExportSgf: '导出为sgf', bpExportingSgf: '正在读取历史并导出 SGF…',
    bpSgfSaved: 'SGF 已保存：{name}', bpSgfBad: '这条历史没有可导出的着法',
    rotTtl: '整体棋子顺时针旋转 90°（坐标轴不动）',
    mirrorTtl: '翻转棋子布局', shiftBtnTtl: '局面步进（整体平移一格）',
    shiftTtl: '局面平移', mvFv: '左右', mvFh: '上下', mvD1: '╲', mvD2: '╱', closeTtl: '关闭',
    mvLeftT: '整体向左平移一格', mvUpT: '整体向上平移一格',
    mvDownT: '整体向下平移一格', mvRightT: '整体向右平移一格',
    log: '分析日志', code: '局面代码', codePh: 'h8h9g7…', chartEmpty: '在棋盘上落子后开始分析',
    codeTtl: '局面代码：小写列字母 + 行号，逐手拼接',
    copyTtl: '复制局面代码 (Ctrl+C)', pasteTtl: '粘贴并载入 (Ctrl+V)',
    importTtl: '导入局面代码/SGF', importBad: '导入失败：文件里没有有效局面',
    importDone: '已导入第一个局面（仅取一个）',
    lgBlack: '黑', lgWhite: '白',
    lang: 'EN', langTtl: '切换到英文 / Switch to English',
    statusInit: '在棋盘上落子，然后点「开始分析」',
    statusRunning: '分析进行中…',
    statusCopyEmpty: '棋盘为空，没有可复制的局面代码',
    statusCopied: '局面代码已复制：{code}',
    statusPasteRun: '分析进行中：先停止再粘贴局面代码',
    statusCodeInvalid: '局面代码无效：{text}',
    statusLoaded: '已从局面代码载入 {n} 手',
    statusReadingClip: '正在读取剪贴板…',
    statusClipInvalid: '剪贴板里没有有效的局面代码',
    statusClipFail: '无法读取剪贴板',
    statusStopping: '正在停止…（当前这一手算完就停）',
    statusAnaOpenPause: '「计算评估」打开时复盘分析暂停：先收起计算评估',
    statusAnaBgBusy: '另一个局面正在后台分析：完成后再展开「计算评估」',
    statusBoardEmpty: '棋盘还是空的：先点击棋盘摆出这盘棋',
    statusUpToDate: '已是最新：需要的棋都已经评估过（要重算请点「清除分析」后重新分析）',
    statusAnaCleared: '已清除分析：棋盘保留，可重新分析',
    statusNoClear: '当前局面还没有分析结果',
    statusQueued: '已排队：正在后台分析「{name}」，完成后自动开始当前局面',
    bpBgDone: '后台分析完成：{name}',
    bpBgStopped: '后台分析已停止：{name}',
    bpClearAna: '清除分析',
    bpReAna: '重新分析',
    statusProgress: '第 {i} / {n} 手 · 第 {k}/{t} 个 · 引擎分析中（{s} 秒）…',
        statusRefine: '精算第 {i} 手（加深到 {s} 秒）…',
    logRefined: '精算完成：关键手额外用了 {n} 秒',
    logRefineFail: '精算关键手未完成（不影响已算出的结果）',
    statusMoveFail: '第 {i} 手没有拿到引擎结果，已跳过',
    statusMoveDone: '第 {i} 手完成 · 黑胜率 {wr} · 评估 {ev}',
    statusStopped: '已停止（本次完成 {done} 手{fail}）',
    failPart: '，{n} 手无结果',
    statusDone: '分析完成：本次 {done} 手{fail}{left}',
    leftPart: ' · 还有 {n} 手待算',
    statusAnaOpen: '「计算评估」已展开：复盘分析已暂停，收起后可继续分析',
    statusAnaClosed: '已收起「计算评估」',
    statusCleared: '已清空：在棋盘上落子，然后点「开始分析」',
    statusRunEdit: '分析进行中：先点「停止分析」再改棋盘',
    statusRunUndo: '分析进行中：先点「停止分析」再撤销',
    statusPlacedResume: '已摆 {n} 手 · 点「继续分析」',
    statusPlaced: '已摆 {n} 手 · 点「开始分析」',
    statusBrowser: '浏览器预览模式：没有宿主引擎，只能摆子和看图表',
    statusHint: '点击棋盘摆局面 · Ctrl+C 复制 / Ctrl+V 粘贴 · 摆好后点「开始分析」',
    logLoaded: '已载入局面代码 · {n} 手',
    logProblem: '问题手 第 {i} 手 {c} · {a}% → {b}%（-{d}%）',
    logResult: '第 {i} 手 {c} · d{depth} · {nodes} · 黑胜率 {wr} · 评估 {ev}{pv}',
    forbid33: '三三禁手', forbid44: '四四禁手', forbidOverline: '长连禁手',
    blackWin: '黑方胜', whiteWin: '白方胜',
    logForbidden: '第 {i} 手 {c} {xy} · {k} · 白方胜（黑方禁手判负）· 黑胜率 {wr} · 评估 {ev}',
    logEnded: '第 {i} 手 {c} · 对局已在第 {e} 手结束（{r}），本手不再评估',
    forbidWin: '{k}，白方胜',
    forbidMulti: '双成五点',
    caughtWin: '白方抓禁手（{fx} 为{k}），白方胜',
    logCaught: '第 {i} 手 {c} {xy} · 白方抓禁手：黑方唯一防点 {fx} 为{k} · 白方胜 · 黑胜率 {wr} · 评估 {ev}',
    logCaughtMulti: '第 {i} 手 {c} {xy} · 白方下一手有 {n} 个成五点（含 {fx}），黑方无法全防 · 白方胜',
    logStart: '开始分析', logContinue: '继续分析（新手增量）',
    logTodo: ' · 待算 {n} 手 · 每手 {s} 秒',
    logMoveFail: '第 {i} 手没有拿到引擎结果，已跳过',
    logStopped: '已停止 · 本次完成 {n} 手',
    logDone: '分析完成 · 本次 {n} 手{fail}',
    logCleared: '已清空棋盘',
    blackWord: '黑', whiteWord: '白',
    hover: '第 {i} 手 {c} · 黑胜率 {b} · 白胜率 {w} · 评估 {ev}'
  },
  en: {
    title: 'Review Analysis', count: 'Moves (B {b} · W {w})',
    mode: 'Analyze', both: 'Both', black: 'Black only', white: 'White only',
    chart: 'Chart', bar: 'Bars', line: 'Curve',
    secs: 'Time', from: 'From', secsUnit: 's', fromUnit: 'move',
    secsTtl: 'Analysis time per move, 0.2-100 s (one decimal supported)', fromTtl: 'Start analysis from this move (skips the opening)',
    showNum: 'Move #', labels: 'Labels', more: 'Settings',
    showNumTtl: 'On: move number on the top half, win rate / score on the bottom; Off: show only the value',
    labelTtl: 'Show win rate / eval on stones',
    show: 'Show', win: 'Win %', eval: 'Eval',
    rule: 'Rule', ruleFree: 'Free', ruleLong: 'No overline', ruleRenju: 'Renju',
    ruleTtl: 'Rule used by the engine and the board; switching requires re-analysis',
    detach: 'Detach', detachTtl: 'Show only the chart in a separate resizable window', detachOpening: 'Opening chart window…', detachFail: 'Could not open the chart window',
    q_best: 'Best', q_good: 'Fine', q_inacc: 'Inaccuracy', q_mistake: 'Mistake',
    q_blunder: 'Blunder', q_severe: 'Severe', q_losing: 'Losing',
    logQuality: 'Problem {i} {c} · {q} · loss {loss}% · best {bx}',
    statusAnalyzed: 'Analyzed to move {k} / total {n}',
    statusNoMoves: 'No game · total 0',
    statusTime: 'Elapsed {u} / est. total {t}',
    statusTimeDone: 'Elapsed {u} / total analysis {t}',
    statusDoneLine: 'Analysis complete',
    statusRunLine: 'Analyzing…',
    statusDoneShort: 'Analysis complete',
    statusStoppedShort: 'Analysis paused',
    statusIdleLine: 'Place stones, then click "Analyze"',
    rangeInfo: 'Moves {a}–{b} of {n} (max 50)',
    rangeTtl: 'Drag the rings outward for a denser chart (max 50 moves), inward for looser; drag the middle to pan',
    ruleChanged: 'Rule changed - analysis cache cleared. Please analyze again',
    run: 'Analyze', stop: 'Stop', stopping: 'Stopping…', resume: 'Continue',
    calc: 'Evaluate', calcClose: 'Close eval', clear: 'Clear analysis',
    export: 'Generate report', exportTtl: 'Generate a Word analysis report (save dialog every time)',
    exportEmpty: 'The board is empty - place the game before generating a report',
    exporting: 'Preparing the analysis report…',
    exportOk: 'Report saved: {p}',
    exportFail: 'Export cancelled or failed',
    prev: 'Previous', next: 'Next', first: 'First move', last: 'Last move',
    prev5: 'Back 5 moves', next5: 'Forward 5 moves', restart: 'New game',
    batch: 'History & Batch', batchCancel: 'Close history & batch',
    batchStart: 'Batch Analysis', batchPause: 'Pause Analysis', batchResume: 'Resume Analysis',
    indep: 'Independent', indepCancel: 'Merge panels', histTitle: 'History & Batch Analysis',
    bpImport: 'Import', bpHistory: 'History', bpBack: 'Back', bpFile: 'File', bpCode: 'Code',
    bpCodeClose: 'Close code', bpLoad: 'Load', bpPaste: 'Paste', bpSelAll: 'Select all', bpExport: 'Export',
    bpDelete: 'Delete', bpExportAll: 'Export all', bpDelOne: 'Delete selected items',
    bpDelAll: 'Delete all (incl. groups)', bpAllRemoved: 'Deleted all items and groups',
    bpDblRename: 'Double-click to rename', bpMoves: '{n} moves',
    bpEmpty: 'No positions yet: import txt/tsv/csv/json with “File”, or type a code with “Code”.',
    bpRename: 'Rename', bpReport: 'Generate report', bpCopy: 'Copy (Ctrl+C)',
    bpLoadBoard: 'Load to board', bpReportOff: 'Not analyzed yet — run analysis before generating a report',
    bpAnalyzing: 'Analyzing: {name}', bpPaused: 'Paused — you can resume', bpDone: 'Batch analysis complete',
    bpPausing: 'Pausing…', bpListEmpty: 'The list is empty',
    bpPauseSingle: 'Batch analysis paused; analyzing the current position only',
    bpImportBad: 'Import failed: invalid format', bpTooManyImport: 'Too many positions: at most 50000 per import',
    bpImported: 'Imported {n} positions', bpImportedBad: 'Imported {n} positions; {b} files were invalid',
    bpSelectExport: 'Select the items to export first', bpSelectDelete: 'Select the items to delete first',
    bpDeleted: 'Deleted {n} items', bpCopied: 'Copied {n} items', bpCleared: 'List cleared',
    bpLoadingHist: 'Loading history: {name}', bpHistDeleteReq: 'Requested deleting {n} history files',
    bpSelectHist: 'Select history entries first', bpHistLoaded: 'History loaded: {name}',
    bpHistBad: 'Invalid history file: {name}', bpHistDeleted: 'History file deleted',
    bpExporting: 'Exporting {n} analyzed games…', bpExported: 'Exported: {name}',
    bpHistSaveFail: 'Could not save history: {name}', bpCsvSaved: 'CSV saved',
    bpClipFail: 'Could not read the clipboard — try again', bpClipNo: 'Clipboard reading is not supported here',
    bpCodeBad: 'Invalid position code', bpCodeSplit: 'Split into {n} blocks by spaces/new lines — press “Load” to add them',
    bpNoAnalyzed: 'No analyzed items', bpAdded: 'Added {n} positions', bpSavedPrev: 'Saved the previous game: {name}',
    bpAnalyzedTag: 'Analyzed', bpPendingTag: 'Pending',
    bpSrc: 'Source', bpSrcAll: 'All sources', bpSrcTrainer: 'Trainer', bpSrcReview: 'Review', bpSrcCode: 'Import',
    bpJson: 'Export JSON', bpJsonSel: 'Export selected JSON', bpJsonGroup: 'Export group JSON', bpJsonDone: 'Exported JSON: {name}',
    bpGrpNew: 'New group', bpGrpEdit: 'Edit group', bpGrpCheck: 'Finish group', bpGrpCancel: 'Cancel',
    bpGrpName: 'Group name', bpGrpAddRow: 'Add import row', bpGrpImport: 'Import', bpGrpSel: 'Select group',
    bpGrpDel: 'Delete visited group (with items)', bpGrpDelNone: 'Visit a group first',
    bpGrpDissolve: 'Ungroup (keep items)', bpGrpFold: 'Collapse / expand group',
    bpGrpDissolved: 'Group dissolved: {name}', bpGrpRemoved: 'Group deleted: {name}', bpGrpHintR: 'Right-click the name for options',
    bpGrpCsv: 'Export group CSV', bpGrpHint: 'With this box selected, New game saves into the group; right-click the name for more',
    bpPen: 'Edit', bpPenOn: 'Editing "{name}": double-click to rename, import positions', bpPenOff: 'Exit edit mode',
    bpGrpDefault: 'Default group', bpMoveGrp: 'Move to group', bpGrpRenamed: 'Group renamed: {name}',
    bpDragJson: 'Drag-out JSON saved: {name}', bpMovedGrp: 'Moved {n} positions to "{name}"',
    bpTime: 'Time', bpFileGroup: 'File',
    bpTrainerHist: 'Trainer history', bpTrainerHistTtl: 'Show only games saved from the trainer (Trainer-…)',
    bpTrainerEmpty: 'Trainer history is empty: use “Save position” in the trainer to map a game here.',
    bpExportSgf: 'Export as SGF', bpExportingSgf: 'Reading the history item and exporting SGF…',
    bpSgfSaved: 'SGF saved: {name}', bpSgfBad: 'This history item has no exportable moves',
    rotTtl: 'Rotate all stones 90° clockwise (grid stays fixed)',
    mirrorTtl: 'Flip stone layout', shiftBtnTtl: 'Shift the whole position by one grid',
    shiftTtl: 'Shift position', mvFv: 'L/R', mvFh: 'U/D', mvD1: '╲', mvD2: '╱', closeTtl: 'Close',
    mvLeftT: 'Shift all stones one step left', mvUpT: 'Shift all stones one step up',
    mvDownT: 'Shift all stones one step down', mvRightT: 'Shift all stones one step right',
    log: 'Analysis log', code: 'Position code', codePh: 'h8h9g7…', chartEmpty: 'Place stones, then start analysis',
    codeTtl: 'Position code: lower-case column letter + row number, one per move',
    copyTtl: 'Copy position code (Ctrl+C)', pasteTtl: 'Paste and load (Ctrl+V)',
    importTtl: 'Import position code / SGF', importBad: 'Import failed: no valid position in the file',
    importDone: 'Imported the first position only',
    lgBlack: 'Black', lgWhite: 'White',
    lang: '中', langTtl: '切换到中文 / Switch to Chinese',
    statusInit: 'Place stones on the board, then click "Analyze"',
    statusRunning: 'Analysis running…',
    statusCopyEmpty: 'The board is empty - nothing to copy',
    statusCopied: 'Position code copied: {code}',
    statusPasteRun: 'Analysis is running - stop it before pasting a position code',
    statusCodeInvalid: 'Invalid position code: {text}',
    statusLoaded: 'Loaded {n} moves from the position code',
    statusReadingClip: 'Reading the clipboard…',
    statusClipInvalid: 'No valid position code in the clipboard',
    statusClipFail: 'Cannot read the clipboard',
    statusStopping: 'Stopping… (finishing the current move)',
    statusAnaOpenPause: '"Evaluate" is open - review analysis is paused. Close it first',
    statusAnaBgBusy: 'Another position is analyzing in the background; open "Evaluate" after it finishes',
    statusBoardEmpty: 'The board is empty - place the game first',
    statusUpToDate: 'Up to date - all required moves are analyzed (use "Clear analysis" to redo)',
    statusAnaCleared: 'Analysis cleared; the board is kept and ready to analyze again',
    statusNoClear: 'There is no analysis result for this position',
    statusQueued: 'Queued: "{name}" is analyzing in the background; the current position will start afterwards',
    bpBgDone: 'Background analysis complete: {name}',
    bpBgStopped: 'Background analysis stopped: {name}',
    bpClearAna: 'Clear analysis',
    bpReAna: 'Re-analyze',
    statusProgress: 'Move {i}/{n} · {k}/{t} · engine analyzing ({s}s)…',
    statusRefine: 'Refining move {i} (deeper, {s}s)…',
    logRefined: 'Refinement done: {n}s extra for the key moves',
    logRefineFail: 'Refinement did not finish (results already computed are kept)',
    statusMoveFail: 'Move {i} has no engine result - skipped',
    statusMoveDone: 'Move {i} done · Black {wr} · Eval {ev}',
    statusStopped: 'Stopped ({done} moves this run{fail})',
    failPart: ', {n} without result',
    statusDone: 'Analysis complete: {done} moves this run{fail}{left}',
    leftPart: ' · {n} moves still pending',
    statusAnaOpen: '"Evaluate" opened - review analysis paused until it is closed',
    statusAnaClosed: '"Evaluate" closed',
    statusCleared: 'Cleared - place stones, then click "Analyze"',
    statusRunEdit: 'Analysis is running - click "Stop" before editing the board',
    statusRunUndo: 'Analysis is running - click "Stop" before undo',
    statusPlacedResume: '{n} moves placed · click "Continue"',
    statusPlaced: '{n} moves placed · click "Analyze"',
    statusBrowser: 'Browser preview - no host engine; you can place stones and view charts only',
    statusHint: 'Click the board to place · Ctrl+C copy / Ctrl+V paste · then click "Analyze"',
    logLoaded: 'Loaded position code · {n} moves',
    logProblem: 'Problem move {i} {c} · {a}% → {b}% (-{d}%)',
    logResult: 'Move {i} {c} · d{depth} · {nodes} · Black {wr} · Eval {ev}{pv}',
    forbid33: 'Double-three', forbid44: 'Double-four', forbidOverline: 'Overline',
    blackWin: 'Black wins', whiteWin: 'White wins',
    logForbidden: 'Move {i} {c} {xy} · {k} · White wins (Black forbidden move) · Black {wr} · Eval {ev}',
    logEnded: 'Move {i} {c} · Game already decided on move {e} ({r}); move not evaluated',
    forbidWin: '{k}; White wins',
    forbidMulti: 'multiple five points',
    caughtWin: 'White catches a forbidden move ({fx} is a {k}); White wins',
    logCaught: 'Move {i} {c} {xy} · White catches a forbidden move: Black\'s only block {fx} is a {k} · White wins · Black {wr} · Eval {ev}',
    logCaughtMulti: 'Move {i} {c} {xy} · White has {n} immediate five points (incl. {fx}); Black cannot block all · White wins',
    logStart: 'Starting analysis', logContinue: 'Continuing analysis (new moves)',
    logTodo: ' · {n} moves pending · {s}s each',
    logMoveFail: 'Move {i} has no engine result - skipped',
    logStopped: 'Stopped · {n} moves this run',
    logDone: 'Analysis complete · {n} moves this run{fail}',
    logCleared: 'Board cleared',
    blackWord: 'Black', whiteWord: 'White',
    hover: 'Move {i} {c} · Black {b} · White {w} · Eval {ev}'
  }
};
function rvaT(key, vars) {
  var lang = (typeof S !== 'undefined' && S.lang === 'en') ? 'en' : 'zh';
  var d = RVA_I18N[lang] || RVA_I18N.zh;
  var s = (d[key] !== undefined) ? d[key] : (RVA_I18N.zh[key] !== undefined ? RVA_I18N.zh[key] : key);
  if (vars) {
    for (var k in vars) {
      if (vars[k] === undefined) continue;
      s = s.split('{' + k + '}').join(String(vars[k]));
    }
  }
  return s;
}
function rvaApplyLang() {
  var en = (S.lang === 'en');
  try { document.body.setAttribute('data-lang', S.lang || 'zh'); } catch (e0) {}
  [].forEach.call(document.querySelectorAll('#rvaPane [data-rva]'), function (el) {
    var k = el.getAttribute('data-rva');
    var v = rvaT(k);
    if (v != null) el.textContent = v;
  });
  var code = rvaEl('rvaCode');
  if (code) { code.placeholder = rvaT('codePh'); code.title = rvaT('codeTtl'); }
  var secs = rvaEl('rvaSecs'); if (secs) secs.title = rvaT('secsTtl');
  var from = rvaEl('rvaFrom'); if (from) from.title = rvaT('fromTtl');
  var sn = rvaEl('rvaShowNum'); if (sn) sn.title = rvaT('showNumTtl');
  var ls = rvaEl('rvaLabelSw'); if (ls) ls.title = rvaT('labelTtl');
  var cp = rvaEl('rvaCopy'); if (cp) cp.title = rvaT('copyTtl');
  var ps = rvaEl('rvaPaste'); if (ps) ps.title = rvaT('pasteTtl');
  var ip = rvaEl('rvaImport'); if (ip) ip.title = rvaT('importTtl');
    var bp = rvaEl('rvaPrev'); if (bp) bp.title = rvaT('prev');
  var bn = rvaEl('rvaNext'); if (bn) bn.title = rvaT('next');
  var bf = rvaEl('rvaFirst'); if (bf) bf.title = rvaT('first');
  var bl = rvaEl('rvaLast'); if (bl) bl.title = rvaT('last');
  var bp5 = rvaEl('rvaPrev5'); if (bp5) bp5.title = rvaT('prev5');
  var bn5 = rvaEl('rvaNext5'); if (bn5) bn5.title = rvaT('next5');
  var br = rvaEl('rvaRot'); if (br) br.title = rvaT('rotTtl');
  var bm = rvaEl('rvaMirror'); if (bm) bm.title = rvaT('mirrorTtl');
  var bs = rvaEl('rvaShift'); if (bs) bs.title = rvaT('shiftBtnTtl');
  var mt = rvaEl('rvaMirrorTtl'); if (mt) mt.textContent = rvaT('mirrorTtl');
  var st = rvaEl('rvaShiftTtl'); if (st) st.textContent = rvaT('shiftTtl');
  var fv = rvaEl('rvaMvFv'); if (fv) { fv.textContent = rvaT('mvFv'); fv.title = rvaT('mvFvT'); }
  var fh = rvaEl('rvaMvFh'); if (fh) { fh.textContent = rvaT('mvFh'); fh.title = rvaT('mvFhT'); }
  var d1 = rvaEl('rvaMvD1'); if (d1) { d1.textContent = rvaT('mvD1'); d1.title = rvaT('mvD1T'); }
  var d2 = rvaEl('rvaMvD2'); if (d2) { d2.textContent = rvaT('mvD2'); d2.title = rvaT('mvD2T'); }
  var mc = rvaEl('rvaMvClose'); if (mc) mc.title = rvaT('closeTtl');
  var sc = rvaEl('rvaShiftClose'); if (sc) sc.title = rvaT('closeTtl');
  var ex = rvaEl('rvaExport');
  if (ex) { ex.textContent = rvaT('export'); ex.title = rvaT('exportTtl'); }
  var ml = rvaEl('rvaMvLeft'); if (ml) ml.title = rvaT('mvLeftT');
  var mu = rvaEl('rvaMvUp'); if (mu) mu.title = rvaT('mvUpT');
  var md = rvaEl('rvaMvDown'); if (md) md.title = rvaT('mvDownT');
  var mr = rvaEl('rvaMvRight'); if (mr) mr.title = rvaT('mvRightT');
  var det = rvaEl('rvaDetach');
  if (det) { det.textContent = rvaT('detach'); det.title = rvaT('detachTtl'); }
  try { document.title = (en ? 'Review and analyze' : '复盘分析') + '（Meter Gomoku 4.57）'; } catch (e1) {}
  rvaSyncPin();
  var htitle = rvaEl('rvaHistTitle');
  if (htitle) htitle.textContent = rvaT('histTitle');
  try { batchApplyLang(); } catch (eBL) {}
  rvaSyncPane();
  if (!RVA.hover) {
    rvaStatus(RVA.run ? rvaT('statusRunning')
      : (RVA.anaOpen ? rvaT('statusAnaOpen')
      : (RVA.lastCompleted ? rvaT('statusUpToDate') : rvaT('statusInit'))));
  }
  try { if (typeof rtRender === 'function') rtRender(); } catch (eRT) {}
  if (RVA.chartWin && HOST) { try { tellHost({ type: 'chartTitle', lang: en ? 'en' : 'zh' }); } catch (eCT) {} }
  RVA.uiLang = S.lang;
    if (RVA.indep) {
    try { rvaIndepSyncDocks(); } catch (eIS) {}
    try { rvaIndepAutoFit(); } catch (eIA) {}
    try { rvaIndepLayout(); } catch (eIL) {}
    try { layoutBoard(); } catch (eLB) {}
    try { rvaDrawChart(); } catch (eRD) {}
  }
}
var RVA_PANE_HTML =
  '<section class="card rva-card" id="rvaPane">' +
    '<div class="card-h rva-hd">' +
      '<span class="ttl" data-rva="title">复盘分析</span>' +
      '<span class="rva-hd-count" id="rvaCount">手数（黑 0 子　白 0 子）</span>' +
      '<button type="button" id="rvaMore" class="btn rva-more" data-rva="more">其他设置</button></div>' +
    '<div class="card-b">' +
      '<div class="rva-setbox" id="rvaSetBox">' +
      '<div class="row" id="rvaModeRow"><label data-rva="mode">分析对象</label>' +
        '<div class="seg s3" id="rvaMode">' +
          '<button type="button" data-rvam="both" data-rva="both" class="on">黑白</button>' +
          '<button type="button" data-rvam="black" data-rva="black">只黑</button>' +
          '<button type="button" data-rvam="white" data-rva="white">只白</button>' +
        '</div></div>' +
      '<div class="row"><label data-rva="rule">规则</label>' +
        '<div class="seg s3" id="rvaRule">' +
          '<button type="button" data-rvar="0" data-rva="ruleFree" class="on">无禁手</button>' +
          '<button type="button" data-rvar="1" data-rva="ruleLong">长连不赢</button>' +
          '<button type="button" data-rvar="2" data-rva="ruleRenju">有禁手</button>' +
        '</div></div>' +
      '<div class="row" id="rvaChartRow"><label data-rva="chart">图表</label>' +
        '<div class="seg s2" id="rvaChartMode">' +
          '<button type="button" data-rvac="bar" data-rva="bar" class="on">柱状图</button>' +
          '<button type="button" data-rvac="line" data-rva="line">曲线</button>' +
        '</div></div>' +
      '<div class="row rva-row-2">' +
        '<span class="rva-half"><label data-rva="secs">分析时长</label>' +
          '<span class="numbox"><input id="rvaSecs" type="number" min="0.2" max="100" step="0.1" value="5" title="每步棋分析时长 0.2~100 秒（支持一位小数）"><span class="unit" data-rva="secsUnit">s</span></span></span>' +
        '<span class="rva-half"><label data-rva="from">起始手数</label>' +
          '<span class="numbox"><input id="rvaFrom" type="number" min="1" max="225" step="1" value="1" title="从第几手开始分析（跳过定式）"><span class="unit" data-rva="fromUnit">手</span></span></span></div>' +
      '<div class="row rva-row-2">' +
        '<span class="rva-half"><label data-rva="showNum">显示手数</label>' +
          '<button type="button" id="rvaShowNum" class="tglbtn on" aria-pressed="true" title="开：手数在上半圆、胜率/分数在下半圆；关：只显示胜率和分数"><span class="tgl"><i></i></span></button></span>' +
        '<span class="rva-half"><label data-rva="labels">棋子标注</label>' +
          '<button type="button" id="rvaLabelSw" class="tglbtn on" aria-pressed="true"><span class="tgl"><i></i></span></button></span></div>' +
      '<div class="row" id="rvaShowRow"><label data-rva="show">显示</label>' +
        '<div class="seg s2" id="rvaShow">' +
          '<button type="button" data-rvas="win" data-rva="win" class="on">胜率</button>' +
          '<button type="button" data-rvas="eval" data-rva="eval">评估</button>' +
        '</div></div>' +
      '</div>' +
      '<div class="rva-actions">' +
        '<button type="button" id="rvaRun" class="btn" data-rva="run">开始分析</button>' +
        '<button type="button" id="rvaAnaBtn" class="btn" data-rva="calc">计算评估</button>' +
        '<button type="button" id="rvaClear" class="btn" data-rva="clear">清除分析</button>' +
      '</div>' +
      '<div class="rva-anahost" id="rvaAnaHost"></div>' +
      '<div class="rva-chartwrap"><canvas id="rvaChart"></canvas></div>' +
      '<div class="rva-chartfoot">' +
        '<div class="rva-legend"><span class="lg"><i style="background:#7a5af8"></i><span data-rva="lgBlack">黑</span></span>' +
          '<span class="lg"><i style="background:#a4d7f5"></i><span data-rva="lgWhite">白</span></span></div>' +
        '<button type="button" id="rvaDetach" class="btn rva-more">独立窗口</button>' +
        '</div>' +
                  '<div class="rva-batchrow"><span class="rva-batchbox" id="rvaBatchBox">' +
        '<button type="button" id="bpIndep" class="btn rva-more rva-pin" style="display:none" title="独立板块" aria-label="独立板块" aria-pressed="false">' +
          '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 3h6l1 6 3 3v2H5v-2l3-3 1-6z"/><path d="M12 14v7"/></svg>' +
        '</button>' +
        '<button type="button" id="rvaBatchBtn" class="btn rva-more">历史与批量</button>' +
        '<button type="button" id="rvaBatchStart" class="btn rva-more" style="display:none" disabled>批量分析</button>' +
      '</span></div>' +
      '<div class="rva-batchp" id="rvaBatchP" style="display:none"></div>' +
      '<div class="rva-logbox" id="rvaLogBox">' +
        '<div class="rva-log-h"><span data-rva="log">引擎日志</span><span class="grow"></span></div>' +
        '<div class="rva-status rva-status-inline" id="rvaStatus">' +
          '<div class="st-l1" id="rvaSt1"></div>' +
          '<div class="st-l2" id="rvaSt2"></div></div>' +
        '<div class="rva-log" id="rvaLog"></div>' +
      '</div>' +
      '<div class="rva-code" id="rvaCodeBox">' +
        '<div class="rva-code-h"><label data-rva="code">局面代码</label><span class="grow"></span>' +
          '<button type="button" id="rvaCopy" class="btn sq2 sym" title="复制局面代码 (Ctrl+C)"><svg viewBox="0 0 16 16" aria-hidden="true"><rect x="5.4" y="5.4" width="8.2" height="8.2" rx="1.5"/><path d="M10.6 5.4V3.8a1.5 1.5 0 0 0-1.5-1.5H3.8a1.5 1.5 0 0 0-1.5 1.5v5.3a1.5 1.5 0 0 0 1.5 1.5h1.6"/></svg></button>' +
          '<button type="button" id="rvaPaste" class="btn sq2 sym" title="粘贴并载入 (Ctrl+V)"><svg viewBox="0 0 16 16" aria-hidden="true"><rect x="3.2" y="3.4" width="9.6" height="10.8" rx="1.6"/><path d="M6.1 3.4V2.7c0-.6.5-1.1 1.1-1.1h1.6c.6 0 1.1.5 1.1 1.1v.7"/></svg></button>' +
          '<button type="button" id="rvaImport" class="btn sq2 sym" title="导入局面代码/SGF"><svg viewBox="0 0 16 16" aria-hidden="true"><path d="M8 2.2v7.2"/><path d="M5.1 6.6L8 9.5l2.9-2.9"/><path d="M2.8 11.3v1.6c0 .6.5 1.1 1.1 1.1h8.2c.6 0 1.1-.5 1.1-1.1v-1.6"/></svg></button>' +
          '<input type="file" id="rvaCodeFile" accept=".sgf,.txt,.tsv,.csv,text/plain,text/csv" style="display:none">' +
        '</div>' +
        '<textarea id="rvaCode" rows="2" spellcheck="false" placeholder="h8h9g7…" title="局面代码：小写列字母 + 行号，逐手拼接"></textarea>' +
      '</div>' +
    '</div>' +
  '</section>';

function rvaEl(id) { return document.getElementById(id); }

function rvaLoadPrefs() {
  try {
    var o = JSON.parse(localStorage.getItem(RVA_PREF_KEY) || 'null') || {};
    if (o.mode === 'both' || o.mode === 'black' || o.mode === 'white') RVA.mode = o.mode;
    if (o.chart === 'bar' || o.chart === 'line') RVA.chart = o.chart;
    if (o.show === 'win' || o.show === 'eval') RVA.show = o.show;
    if (typeof o.label === 'boolean') RVA.label = o.label;
    if (typeof o.showNum === 'boolean') RVA.showNum = o.showNum;
    if (o.secs >= 0.2 && o.secs <= 100) RVA.secs = Math.round(o.secs * 10) / 10;
    if (o.from >= 1 && o.from <= 225) RVA.from = Math.round(o.from);
  } catch (e) {}
}
function rvaSavePrefs() {
  try {
    localStorage.setItem(RVA_PREF_KEY, JSON.stringify({
      mode: RVA.mode, chart: RVA.chart, show: RVA.show, label: RVA.label,
      showNum: RVA.showNum, secs: RVA.secs, from: RVA.from }));
  } catch (e) {}
}

var RVA_GAME_KEY = 'gbcalc.rva.game.v1';
var __rvaGameTimer = 0;
function rvaSaveGameNow() {
  if (!RVA_MODE) return;
  try {
    var o = { ts: Date.now(), rule: (+S.rule || 0), lastCompleted: !!RVA.lastCompleted,
              doneN: RVA.doneN || 0, moves: [], res: {} };
    for (var i = 0; i < G.moves.length; i++) {
      var m = G.moves[i];
      o.moves.push([m.x, m.y, m.c]);
    }
    for (var k in RVA.res) { if (RVA.res[k]) o.res[k] = RVA.res[k]; }
    localStorage.setItem(RVA_GAME_KEY, JSON.stringify(o));
  } catch (e) {}
}
function rvaSaveGameSoon() {
  if (!RVA_MODE) return;
  if (__rvaGameTimer) clearTimeout(__rvaGameTimer);
  __rvaGameTimer = setTimeout(function () { __rvaGameTimer = 0; rvaSaveGameNow(); try { batchBoardHistory(false); } catch (eBH) {} }, 120);
}
function markRuleManual() {
  S.ruleManual = true;
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}') || {};
    st.ruleManual = true;
    localStorage.setItem('gbcalc.settings.v1', JSON.stringify(st));
  } catch (e) {}
}
function ruleManualOn() {
  if (S.ruleManual) return true;
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}') || {};
    return !!st.ruleManual;
  } catch (e) { return false; }
}
function rvaSaveRuleSetting(r) {
  S.rule = r;
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}') || {};
    st.rule = r;
    localStorage.setItem('gbcalc.settings.v1', JSON.stringify(st));
  } catch (e) {}
  try { saveRuleGlobal(r); } catch (e2) {}
  rvaSaveGameSoon();
}
function rvaRestoreGame() {
  if (!RVA_MODE) return false;
  var o = null;
  try { o = JSON.parse(localStorage.getItem(RVA_GAME_KEY) || 'null'); } catch (e) { o = null; }
  if (!o || !o.moves || !o.moves.length) return false;
  var mv = [];
  for (var i = 0; i < o.moves.length && i < 225; i++) {
    var a = o.moves[i];
    if (!a) return false;
    var x = +a[0], y = +a[1], c = +a[2];
    if (!(x >= 0 && x < N && y >= 0 && y < N && (c === 1 || c === 2))) return false;
    mv.push({ x: x, y: y, c: c });
  }
  if (!mv.length) return false;
  if (o.rule === 0 || o.rule === 1 || o.rule === 2) S.rule = o.rule;
  G.board = newBoard();
  G.moves = mv; G.redo = []; G.curve = []; G.heat = []; G.nums = [];
  G.review = null; G.missRings = []; G.navMark = null;
  for (var j = 0; j < mv.length; j++) G.board[mv[j].y][mv[j].x] = mv[j].c;
  G.over = recomputeOver();
  RVA.res = {}; RVA.pos = {};
  if (o.res && typeof o.res === 'object') {
    for (var k in o.res) {
      var idx = +k;
      if (idx >= 1 && idx <= mv.length && o.res[k]) RVA.res[idx] = o.res[k];
    }
  }
  var stale = rvaSanitizeRes();
  RVA.lastCompleted = !stale && !!o.lastCompleted && Object.keys(RVA.res).length > 0;
    RVA.doneN = RVA.lastCompleted
    ? Math.max(0, Math.min(mv.length, +o.doneN || mv.length)) : 0;
  RVA.everRan = RVA.lastCompleted;
  RVA.hover = 0; RVA.hoverText = ''; RVA.hoverPart = ''; RVA.hoverSeries = ''; RVA._hoverKey = '';
  RVA.vA = 0; RVA.vB = 0; RVA.rangeN = 0; RVA.rangeUser = false;
  return true;
}

function rvaClampSecs(v) {
  v = parseFloat(v);
  if (!(v >= 0.2)) v = 0.2;
  if (v > 100) v = 100;
  return Math.round(v * 10) / 10;   }
function rvaClampFrom(v) {
  v = parseInt(v, 10);
  if (!(v >= 1)) v = 1;
  var n = Math.max(1, G.moves.length);
  if (v > n) v = n;
  if (v > 225) v = 225;
  return v;
}

function rvaSyncPane() {
  var n = G.moves.length;
  var nb = 0;
  for (var bi = 0; bi < n; bi++) if (G.moves[bi].c === 1) nb++;
  var cnt = rvaEl('rvaCount');
  if (cnt) cnt.textContent = rvaT('count', { b: nb, w: n - nb });
  [].forEach.call(document.querySelectorAll('#rvaMode button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-rvam') === RVA.mode);
  });
  [].forEach.call(document.querySelectorAll('#rvaChartMode button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-rvac') === RVA.chart);
  });
  [].forEach.call(document.querySelectorAll('#rvaShow button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-rvas') === RVA.show);
  });
  [].forEach.call(document.querySelectorAll('#rvaRule button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-rvar') === String(+S.rule || 0));
  });
  try { rvaOpeningLogSync(); } catch (eOp) {}
  syncTgl(rvaEl('rvaShowNum'), !!RVA.showNum);
  syncTgl(rvaEl('rvaLabelSw'), !!RVA.label);
  S.rvNum = !!RVA.showNum;
  var sec = rvaEl('rvaSecs');
  if (sec && document.activeElement !== sec) sec.value = String(RVA.secs);
  var from = rvaEl('rvaFrom');
  if (from && document.activeElement !== from) from.value = String(Math.min(RVA.from, Math.max(1, n)));
  if (from) { from.max = String(Math.max(1, n)); }
  var hasAnyRes = !!(RVA.res && Object.keys(RVA.res).length);
    var addedAfterDone = RVA.lastCompleted && G.moves.length > (RVA.doneN || 0);
  var runTxt = RVA.run ? (RVA.stop ? rvaT('stopping') : rvaT('stop'))
                       : (RVA.lastCompleted ? (addedAfterDone ? rvaT('resume') : rvaT('bpReAna'))
                          : (hasAnyRes ? rvaT('resume') : rvaT('run')));
  var run = rvaEl('rvaRun');
  if (run) {
    run.textContent = runTxt;
    run.classList.toggle('accent', !!RVA.run);
    run.disabled = !!RVA.anaOpen;
    run.title = RVA.anaOpen ? rvaT('statusAnaOpenPause') : '';
  }
  var brun = rvaEl('rvaBoardRun');
  if (brun) {
    brun.textContent = runTxt;
    brun.classList.toggle('accent', !!RVA.run);
    brun.disabled = !!RVA.anaOpen;
    brun.title = RVA.anaOpen ? rvaT('statusAnaOpenPause') : '';
  }
  var prev = rvaEl('rvaPrev');
  if (prev) prev.disabled = !!RVA.run || !n;
  var next = rvaEl('rvaNext');
  if (next) next.disabled = !!RVA.run || !(G.redo && G.redo.length);
  var first = rvaEl('rvaFirst');
  if (first) first.disabled = !!RVA.run || !n;
  var prev5 = rvaEl('rvaPrev5');
  if (prev5) prev5.disabled = !!RVA.run || !n;
  var last = rvaEl('rvaLast');
  if (last) last.disabled = !!RVA.run || !(G.redo && G.redo.length);
  var next5 = rvaEl('rvaNext5');
  if (next5) next5.disabled = !!RVA.run || !(G.redo && G.redo.length);
  var rst = rvaEl('rvaRestart');
  if (rst) rst.textContent = rvaT('restart');
}

function syncTgl(el, on) {
  if (!el) return;
  el.classList.toggle('on', !!on);
  el.setAttribute('aria-pressed', on ? 'true' : 'false');
}

function rvaAnalyzedTo() {
  var n = rvaAllMoves().length, k = 0;
  for (var i = 1; i <= n; i++) if (RVA.res[i]) k = i;
  return k;
}
function rvaInfoTextFor(i) {
  var d = RVA.res[i];
  var mv = rvaAllMoves()[i - 1];
  if (!d || !mv || !rvaWanted(mv)) return '';
  var wr = (typeof d.wr === 'number' && isFinite(d.wr)) ? Math.round(d.wr * 100) : null;
  var ev = (typeof d.ev === 'number' && isFinite(d.ev)) ? scoreTxt(d.ev) : '-';
  var txt = rvaT('hover', {
    i: i, c: rvaT(mv.c === 1 ? 'blackWord' : 'whiteWord'),
    b: (wr == null ? '-' : wr + '%'),
    w: (wr == null ? '-' : (100 - wr) + '%'),
    ev: ev
  });
  if (d.forced) {
    var fxH = (d.fx >= 0) ? coordName(d.fx, d.fy).toUpperCase() : '-';
    txt += ' · ' + (d.forbid === 'multi' ? rvaT('forbidMulti') + rvaT('whiteWin')
      : rvaT('caughtWin', { fx: fxH, k: rvaForbidName(d.forbid) }));
  } else if (d.forbid) txt += ' · ' + rvaT('forbidWin', { k: rvaForbidName(d.forbid) });
  if (d.quality && d.quality !== 'best' && d.quality !== 'good')
    txt += ' · ' + rvaQualityText(d.quality);
  return txt;
}
function rvaDefaultInfoText() {
  var k = rvaAnalyzedTo();
  return k ? rvaInfoTextFor(k) : '';
}
function rvaStatusRender() {
  var running = !!RVA.run;
  var n = rvaAllMoves().length;
  var done = !running && n > 0 && !!RVA.lastCompleted;
  var info = RVA.hoverText || rvaDefaultInfoText();
  var st = running ? rvaT('statusRunLine') : (done ? rvaT('statusDoneLine') : '');
      var hi = (RVA.hover && RVA.hoverText) ? RVA.hover : rvaAnalyzedTo();
  var hmv = hi ? rvaAllMoves()[hi - 1] : null;
  var hser = '';
  if (info) {
    if (RVA.hover && RVA.hoverText && (RVA.hoverSeries === 'b' || RVA.hoverSeries === 'w')) hser = RVA.hoverSeries;
    else if (hmv) hser = (hmv.c === 1) ? 'b' : 'w';
  }
  var icol = (hser === 'b') ? '#a08bff' : (hser === 'w' ? '#7fd0f7' : '');
  var box = rvaEl('rvaStatus');
  if (box) {
    box.classList.toggle('st-run', running);
    box.classList.toggle('st-done', done);
    box.classList.toggle('st-idle', !running && !done);
  }
  var l1 = rvaEl('rvaSt1');
  if (l1) { l1.textContent = info; l1.style.color = info ? icol : ''; }
  var l2 = rvaEl('rvaSt2');
  if (l2) l2.textContent = st;
    var ib = rvaEl('rvcInfo');
  if (ib) {
    ib.textContent = info; ib.title = info;
    ib.style.color = info ? icol : '';
    ib.classList.toggle('on', !!info);
  }
  try { rvaBroadcastSoon(); } catch (eBc) {}
}
function rvaStatus(txt) {
  RVA.statusText = String(txt == null ? '' : txt);
  rvaStatusRender();
}
function rvaStatusTickStart() {
  if (RVA.statusTimer) return;
  RVA.statusTimer = setInterval(function () {
    if (!RVA.run) { clearInterval(RVA.statusTimer); RVA.statusTimer = 0; }
    rvaStatusRender();
  }, 500);
}

var RVA_RANGE_MAX = 225;
var RVA_RANGE_DEF = 12;
function rvaAllMoves() {
  if (!RVA_MODE) return G.moves;
  var out = G.moves.slice();
  for (var gi = G.redo.length - 1; gi >= 0; gi--) {
    var ch = G.redo[gi];
    if (!ch) continue;
    for (var cj = 0; cj < ch.length; cj++) if (ch[cj]) out.push(ch[cj]);
  }
  return out;
}
function rvaRangeMinSpan(n) { return Math.min(5, n); }
function rvaRangeClamp() {
  var n = rvaAllMoves().length;
  if (!n) { RVA.vA = 0; RVA.vB = 0; return; }
  if (RVA.vB > n) RVA.vB = n;
  if (RVA.vA < 1) RVA.vA = 1;
  if (RVA.vA > RVA.vB) RVA.vA = RVA.vB;
  var minSpan = rvaRangeMinSpan(n);
  if (RVA.vB - RVA.vA + 1 < minSpan) {
    RVA.vB = Math.min(n, RVA.vA + minSpan - 1);
    RVA.vA = Math.max(1, RVA.vB - minSpan + 1);
  }
  if (RVA.vB - RVA.vA + 1 > RVA_RANGE_MAX) RVA.vA = RVA.vB - RVA_RANGE_MAX + 1;
}
function rvaRangeEnsure(force) {
  var n = rvaAllMoves().length;
  if (!n) { RVA.vA = 0; RVA.vB = 0; RVA.rangeN = 0; return; }
  if (force || !(RVA.vA >= 1 && RVA.vB >= RVA.vA && RVA.vB <= n)) {
        var span0 = Math.min(n, RVA_RANGE_DEF);
    RVA.vB = n;
    RVA.vA = n - span0 + 1;
    RVA.rangeUser = false;
  } else if (RVA.rangeN && n > RVA.rangeN && RVA.vB === RVA.rangeN) {
            var keep = RVA.rangeUser ? (RVA.vB - RVA.vA + 1) : Math.min(n, RVA_RANGE_DEF);
    RVA.vB = n;
    RVA.vA = Math.max(1, n - keep + 1);
  }
  rvaRangeClamp();
  RVA.rangeN = n;
}
function rvaRangeSet(a, b, fromDrag) {
  var n = rvaAllMoves().length;
  if (!n) { RVA.vA = 0; RVA.vB = 0; return; }
  a = Math.round(a); b = Math.round(b);
  if (b - a + 1 > RVA_RANGE_MAX) {
    if (fromDrag === 'a') b = a + RVA_RANGE_MAX - 1;
    else a = b - RVA_RANGE_MAX + 1;
  }
  var minSpan = rvaRangeMinSpan(n);
  if (b - a + 1 < minSpan) {
    if (fromDrag === 'a') b = a + minSpan - 1;
    else a = b - minSpan + 1;
  }
  if (a < 1) { b += 1 - a; a = 1; }
  if (b > n) { a -= b - n; b = n; }
  if (a < 1) a = 1;
  if (b < a) b = a;
  RVA.vA = a; RVA.vB = b;
  RVA.rangeUser = true;
  if (RVC_MODE && !RVA._applyingSnap && fromDrag) rvcSendCmd({ a: a, b: b });
  else if (!RVC_MODE) rvaBroadcastSoon();
}
function rvaRangeSyncUI() {}
function rvaBindChart() {
  var cv = rvaEl('rvaChart');
  if (!cv) return;
  var drag = null;
  cv.addEventListener('mousemove', function (ev) {
    if (drag) return;
    var i = rvaHoverFromEvent(ev);
    rvaSetHover(i, RVA.hoverPart, RVA.hoverSeries);
  });
  cv.addEventListener('mouseleave', function () { if (!drag) rvaSetHover(0); });
  function posX(g, i) {
    var n = rvaAllMoves().length;
    return g.slider.x0 + (g.slider.x1 - g.slider.x0) * (n <= 1 ? 0.5 : (i - 1) / (n - 1));
  }
  cv.addEventListener('pointerdown', function (ev) {
    var g = RVA.geo;
    if (!g || !g.slider) return;
    var r = cv.getBoundingClientRect();
    var x = ev.clientX - r.left, y = ev.clientY - r.top;
    if (Math.abs(y - g.slider.y) > 12) return;
    var n = rvaAllMoves().length;
    if (!n) return;
    var xa = posX(g, RVA.vA), xb = posX(g, RVA.vB);
    if (Math.abs(x - xa) <= 9) drag = 'a';
    else if (Math.abs(x - xb) <= 9) drag = 'b';
    else if (x > Math.min(xa, xb) && x < Math.max(xa, xb))
      drag = { panX: x, panA: RVA.vA, panB: RVA.vB };
    else return;
    RVA._chartDrag = true;
    try { cv.setPointerCapture(ev.pointerId); } catch (ePC) {}
    try { rvaSetHover(0); } catch (eH) {}
    ev.preventDefault();
  });
  cv.addEventListener('pointermove', function (ev) {
    if (!drag) return;
    var g = RVA.geo;
    if (!g || !g.slider) return;
    var n = rvaAllMoves().length;
    if (!n) return;
    var r = cv.getBoundingClientRect();
    var x = ev.clientX - r.left;
    var w = Math.max(1, g.slider.x1 - g.slider.x0);
    var t = Math.max(0, Math.min(1, (x - g.slider.x0) / w));
    var i = Math.round(1 + t * (n - 1));
    if (drag === 'a') rvaRangeSet(Math.min(i, RVA.vB), RVA.vB, 'a');
    else if (drag === 'b') rvaRangeSet(RVA.vA, Math.max(i, RVA.vA), 'b');
    else {
      var span = drag.panB - drag.panA;
      var i0 = Math.round(1 + Math.max(0, Math.min(1, (drag.panX - g.slider.x0) / w)) * (n - 1));
      var a = drag.panA + (i - i0);
      if (a < 1) a = 1;
      if (a + span > n) a = n - span;
      rvaRangeSet(a, a + span, 'pan');
    }
    rvaDrawChart();
    ev.preventDefault();
  });
  function up(ev) {
    drag = null;
    RVA._chartDrag = false;
    try { cv.releasePointerCapture(ev.pointerId); } catch (eRC) {}
  }
  cv.addEventListener('pointerup', up);
  cv.addEventListener('pointercancel', up);
}

function rvaApplyShowOptions() {
  S.rvNum = !!RVA.showNum;
  rvaRangeEnsure();
  try { paint(); } catch (eP) {}
}
function rvaPersistShow() {
  S.showNum = !!RVA.showNum;
  S.coordOn = RVA.coordOn !== false;
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}') || {};
    st.showNum = S.showNum; st.coordOn = S.coordOn;
    localStorage.setItem('gbcalc.settings.v1', JSON.stringify(st));
  } catch (eS) {}
}

var RVA_CHART_KEY = 'gbcalc.rva.chartwin';
function rvaSnapshot() {
  var allM = rvaAllMoves();
  var n = allM.length;
  var res = {};
  for (var i = 1; i <= n; i++) {
    var d = RVA.res[i];
    if (!d) continue;
    res[i] = { wr: d.wr, ev: d.ev, quality: d.quality || '', lossWr: d.lossWr };
  }
  var log = [];
  var box = rvaEl('rvaLog');
  if (box) {
    var kids = box.children;
    var start = Math.max(0, kids.length - 90);
    for (var l = start; l < kids.length; l++) log.push(kids[l].textContent || '');
  }
  var s1 = rvaEl('rvaSt1'), s2 = rvaEl('rvaSt2'), s3 = rvaEl('rvaSt3');
  return {
    moves: allM.map(function (m) { return [m.x, m.y, m.c]; }),
    res: res, mode: RVA.mode, chart: RVA.chart, show: RVA.show,
    label: !!RVA.label, showNum: !!RVA.showNum, run: !!RVA.run,
    done: !!RVA.lastCompleted, secs: RVA.secs, from: RVA.from,
    a: RVA.vA, b: RVA.vB, n: n,
    st1: s1 ? s1.textContent : '', st2: s2 ? s2.textContent : '', st3: s3 ? s3.textContent : '',
    lang: (typeof S !== 'undefined' && S.lang === 'en') ? 'en' : 'zh',
    log: log
  };
}
function rvaBroadcast() {
  if (RVC_MODE || !RVA.chartWin) return;
  var snap = rvaSnapshot();
  if (HOST) { try { tellHost({ type: 'chartSync', snap: snap }); } catch (eB) {} }
  else { try { localStorage.setItem('gbcalc.rva.snap.v1', JSON.stringify(snap)); } catch (eL) {} }
}
var RVA_BC_TIMER = 0;
function rvaBroadcastSoon() {
  if (RVC_MODE || !RVA.chartWin) return;
  if (RVA_BC_TIMER) clearTimeout(RVA_BC_TIMER);
  RVA_BC_TIMER = setTimeout(function () { RVA_BC_TIMER = 0; rvaBroadcast(); }, 70);
}
function rvaSetChartWin(on, quiet) {
  on = !!on;
  RVA.chartWin = on;
  if (on && HOST) { try { tellHost({ type: 'chartTitle', lang: (S.lang === 'en') ? 'en' : 'zh' }); } catch (eT2) {} }
  document.body.classList.toggle('chartdet', on);
  try { localStorage.setItem(RVA_CHART_KEY, on ? '1' : '0'); } catch (eS) {}
  if (on) rvaBroadcast();
  else rvaDrawChart();
}
function rvaOpenDetached() {
  if (RVC_MODE) return;
  if (!HOST) return;
  try { tellHost({ type: 'chartTitle' }); } catch (eT) {}
  try { tellHost({ type: 'openChart' }); } catch (eO) {}
}
function rvaChartCmdApply(cmd) {
  if (!cmd) return;
  var ch = false;
  if (cmd.mode === 'both' || cmd.mode === 'black' || cmd.mode === 'white') {
    if (RVA.mode !== cmd.mode) { RVA.mode = cmd.mode; ch = true; }
  }
  if (cmd.chart === 'bar' || cmd.chart === 'line') {
    if (RVA.chart !== cmd.chart) { RVA.chart = cmd.chart; ch = true; }
  }
  if (cmd.show === 'win' || cmd.show === 'eval') {
    if (RVA.show !== cmd.show) { RVA.show = cmd.show; ch = true; }
  }
  if (+cmd.a >= 1 && +cmd.b >= +cmd.a) {
    if (RVA.vA !== +cmd.a || RVA.vB !== +cmd.b) {
      RVA.vA = +cmd.a; RVA.vB = +cmd.b; RVA.rangeUser = true; ch = true;
      rvaRangeClamp();
    }
  }
  if (!ch) return;
  rvaRangeSyncUI();
  rvaSavePrefs(); rvaSyncPane(); paint(); rvaDrawChart(); rvaBroadcast();
}


function rvaInvalidateFrom(n) {
  for (var k in RVA.res) if (+k >= n) delete RVA.res[k];
    for (var p in RVA.pos) if (+p >= n) delete RVA.pos[p];
}

function rvaLog(text, bad) {
  var box = rvaEl('rvaLog');
  if (!box) return;
  var div = document.createElement('div');
  div.className = 'rva-log-line' +
    (typeof bad === 'string' ? ' ' + bad : (bad ? ' bad' : ''));
  div.textContent = text;
  box.appendChild(div);
  while (box.children.length > 200) box.removeChild(box.firstChild);
  box.scrollTop = box.scrollHeight;
}
function rvaLogClear() {
  var box = rvaEl('rvaLog');
  if (box) box.innerHTML = '';
}
function rvaFmtNodes(n) {
  n = +n || 0;
  if (n >= 1e9) return (n / 1e9).toFixed(2) + 'G';
  if (n >= 1e6) return (n / 1e6).toFixed(2) + 'M';
  if (n >= 1e3) return (n / 1e3).toFixed(1) + 'K';
  return String(n);
}

function rvaCodeValue() {
  try { return movesToCode(G.moves); } catch (e) { return ''; }
}
function rvaSyncCode() {
  var ta = rvaEl('rvaCode');
  if (ta && document.activeElement !== ta) ta.value = rvaCodeValue();
}
function rvaCopyCode() {
  var code = rvaCodeValue();
  if (!code) { rvaStatus(rvaT('statusCopyEmpty')); return; }
  var ta = rvaEl('rvaCode');
  if (ta) ta.value = code;
  try {
    if (navigator.clipboard && navigator.clipboard.writeText)
      navigator.clipboard.writeText(code).catch(function () {});
  } catch (eC) {}
  if (HOST) { try { tellHost({ type: 'copy', text: code }); } catch (eH) {} }
  rvaStatus(rvaT('statusCopied', { code: code }));
}
function rvaApplyCodeText(text) {
  if (RVA.run) { rvaStatus(rvaT('statusPasteRun')); return false; }
  var mv = [];
  try { mv = parseCode(String(text || '').trim()) || []; } catch (e) { mv = []; }
  if (!mv.length) {
    rvaStatus(rvaT('statusCodeInvalid', { text: String(text || '').slice(0, 48) }));
    return false;
  }
  rvaCancelAuto();
  RVA.res = {};
  RVA.pos = {};
  RVA.everRan = false;
  RVA.lastCompleted = false; RVA.doneN = 0;
  RVA.anaMs = 0; RVA.runStart = 0;
  RVA.vA = 0; RVA.vB = 0;
  RVA.scrollN = 0;
  RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
  G.board = newBoard();
  G.moves = []; G.redo = []; G.curve = []; G.heat = []; G.nums = [];
  G.over = false; G.review = null; G.missRings = []; G.navMark = null;
  for (var i = 0; i < mv.length; i++) {
    var x = mv[i][0], y = mv[i][1], c = mv[i][2];
    if (!(x >= 0 && x < N && y >= 0 && y < N)) continue;
    G.board[y][x] = c;
    G.moves.push({ x: x, y: y, c: c });
  }
  var ta = rvaEl('rvaCode');
  if (ta) ta.value = rvaCodeValue();
  rvaLogClear();
  rvaLog(rvaT('logLoaded', { n: G.moves.length }));
  rvaSyncPane();
  paint();
  rvaDrawChart();
  rvaSaveGameSoon();
  rvaStatus(rvaT('statusLoaded', { n: G.moves.length }));
  return true;
}
function rvaPasteCode() {
  if (HOST) {
    rvaStatus(rvaT('statusReadingClip'));
    try { tellHost({ type: 'paste' }); } catch (e) {}
    return;
  }
  try {
    if (navigator.clipboard && navigator.clipboard.readText) {
      navigator.clipboard.readText().then(function (t) {
        if (!rvaApplyCodeText(t)) rvaStatus(rvaT('statusClipInvalid'));
      }).catch(function () { rvaStatus(rvaT('statusClipFail')); });
    } else rvaStatus(rvaT('statusClipFail'));
  } catch (e) { rvaStatus(rvaT('statusClipFail')); }
}

function rvaMissingIndex() {
  var from = Math.max(1, Math.min(G.moves.length || 1, RVA.from | 0));
  for (var i = from; i <= G.moves.length; i++) {
    var m = G.moves[i - 1];
    if (rvaWanted(m) && !RVA.res[i]) return i;
  }
  return 0;
}
function rvaStatusPlaced() {
  var n = G.moves.length;
  if (RVA.lastCompleted && rvaMissingIndex()) rvaStatus(rvaT('statusPlacedResume', { n: n }));
  else if (RVA.lastCompleted) rvaStatus(rvaT('statusUpToDate'));
  else rvaStatus(rvaT('statusPlaced', { n: n }));
}
function rvaCancelAuto() {
  if (RVA.autoTimer) { clearTimeout(RVA.autoTimer); RVA.autoTimer = 0; }
}

function rvaWanted(m) {
  if (RVA.mode === 'black') return m && m.c === 1;
  if (RVA.mode === 'white') return m && m.c === 2;
  return !!m;
}

function rvaColorFor(wr) {
    var t = (typeof wr === 'number' && isFinite(wr)) ? Math.max(0, Math.min(1, wr)) : 0.5;
  return 'hsl(' + (t * 120).toFixed(0) + ',92%,55%)';
}

function drawRvaStoneLabels(ctx, pad, gap, r) {
  if (!RVA.label || !G.moves.length) return;
  var center = !RVA.showNum;
  ctx.save();
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.lineJoin = 'round';
    ctx.shadowBlur = 0;
  ctx.shadowColor = 'rgba(0,0,0,0)';
  ctx.globalAlpha = 1;
  for (var i = 1; i <= G.moves.length; i++) {
    var d = RVA.res[i];
    if (!d) continue;
    var m = G.moves[i - 1];
    if (!rvaWanted(m)) continue;
        var wrB = (typeof d.wr === 'number' && isFinite(d.wr)) ? d.wr : null;
    var wr = (wrB == null) ? null : (m.c === 1 ? wrB : 1 - wrB);
    var evB = (typeof d.ev === 'number' && isFinite(d.ev)) ? d.ev : NaN;
    var evM = isFinite(evB) ? (m.c === 1 ? evB : -evB) : NaN;
    var txt;
    if (RVA.show === 'eval') {
      txt = isFinite(evM) ? scoreTxt(evM) : '-';
      if (wr == null && isFinite(evM)) wr = scoreWin(evM);
    } else {
      txt = (wr == null) ? '-' : (Math.round(wr * 100) + '%');
    }
    var px = pad + m.x * gap;
    var cy = pad + m.y * gap;
        var fs = center ? Math.max(8, r * 0.72) : Math.max(7, r * 0.55);
    var maxW = r * 1.60;
    ctx.font = '700 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
    while (fs > 5.0 && ctx.measureText(txt).width > maxW) {
      fs -= 0.25;
      ctx.font = '700 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
    }
    var ty = center ? (cy + 0.5) : (cy + r * 0.40);
    if (m.c === 2) {
      ctx.strokeStyle = 'rgba(0,0,0,.88)';
      ctx.lineWidth = Math.max(0.75, fs * 0.06);
      ctx.strokeText(txt, px, ty);
    }
    ctx.fillStyle = rvaColorFor(wr);
    ctx.fillText(txt, px, ty);
  }
  ctx.restore();
}

function rvaRepT(zh, en) { return (typeof S !== 'undefined' && S.lang === 'en') ? en : zh; }
function rvaRepForbid(kind) {
  if (kind === 'overline') return rvaRepT('长连禁手', 'Overline');
  if (kind === '44') return rvaRepT('四四禁手', 'Double-four');
  if (kind === '33') return rvaRepT('三三禁手', 'Double-three');
  return '';
}

function rvaExportBoardPng() {
  var SZ = 1000;
  var cv = document.createElement('canvas');
  cv.width = SZ; cv.height = SZ;
  var ctx = cv.getContext('2d');
  var wood = ctx.createLinearGradient(0, 0, SZ, SZ);
  wood.addColorStop(0, '#f0d5a6');
  wood.addColorStop(0.55, '#e8c88e');
  wood.addColorStop(1, '#ddb877');
  ctx.fillStyle = wood;
  ctx.fillRect(0, 0, SZ, SZ);

  var axis = 58, pad = axis + 10, gap = (SZ - pad * 2) / (N - 1);
  ctx.strokeStyle = '#6b4a26';
  ctx.lineWidth = 1.6;
  ctx.beginPath();
  for (var i = 0; i < N; i++) {
    var p = pad + i * gap;
    ctx.moveTo(pad, p); ctx.lineTo(SZ - pad, p);
    ctx.moveTo(p, pad); ctx.lineTo(p, SZ - pad);
  }
  ctx.stroke();
  ctx.lineWidth = 3.2;
  ctx.strokeRect(pad, pad, gap * (N - 1), gap * (N - 1));

  ctx.fillStyle = '#4a3418';
  [[3, 3], [11, 3], [7, 7], [3, 11], [11, 11]].forEach(function (s) {
    ctx.beginPath();
    ctx.arc(pad + s[0] * gap, pad + s[1] * gap, Math.max(3, gap * 0.085), 0, Math.PI * 2);
    ctx.fill();
  });

  ctx.fillStyle = '#5c4326';
  ctx.font = '600 22px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  var mid = pad * 0.5;
  for (var ci = 0; ci < N; ci++) {
    var cx = pad + ci * gap;
    ctx.fillText(String.fromCharCode(65 + ci), cx, mid);
    ctx.fillText(String.fromCharCode(65 + ci), cx, SZ - mid);
    ctx.fillText(String(N - ci), mid, cx);
    ctx.fillText(String(N - ci), SZ - mid, cx);
  }

  var r = gap * 0.48;
  G.moves.forEach(function (m) {
    var sx = pad + m.x * gap, sy = pad + m.y * gap;
    var grd = ctx.createRadialGradient(sx - r * 0.34, sy - r * 0.40, r * 0.08,
                                       sx, sy, r * 1.03);
    if (m.c === 1) {
      grd.addColorStop(0, '#5c5852');
      grd.addColorStop(0.45, '#26221f');
      grd.addColorStop(1, '#050505');
    } else {
      grd.addColorStop(0, '#ffffff');
      grd.addColorStop(0.60, '#f7f2e6');
      grd.addColorStop(1, '#d5cdb9');
    }
    ctx.beginPath();
    ctx.arc(sx, sy, r, 0, Math.PI * 2);
    ctx.fillStyle = grd;
    ctx.fill();
    ctx.lineWidth = 1.4;
    ctx.strokeStyle = (m.c === 1) ? 'rgba(0,0,0,.88)' : 'rgba(118,108,90,.82)';
    ctx.stroke();
  });

  var showNum = true;     var showVal = true;     var lastIdx = G.moves.length;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.lineJoin = 'round';
  G.moves.forEach(function (m, idx) {
    var i = idx + 1;
    var sx = pad + m.x * gap, sy = pad + m.y * gap;
    var d = RVA.res[i];
    var vw = null, vt = '-';
    if (d) {
      var wrB = (typeof d.wr === 'number' && isFinite(d.wr)) ? d.wr : null;
      var evB = (typeof d.ev === 'number' && isFinite(d.ev)) ? d.ev : null;
      var wrM = (wrB == null) ? null : (m.c === 1 ? wrB : 1 - wrB);
      var evM = (evB == null) ? null : (m.c === 1 ? evB : -evB);
      vw = wrM;
      vt = (RVA.show === 'eval')
        ? (evM == null ? '-' : scoreTxt(evM))
        : (wrM == null ? '-' : (Math.round(wrM * 100) + '%'));
      if (RVA.show !== 'eval' && wrM == null && evM != null) vw = scoreWin(evM);
      if (RVA.show === 'eval' && wrM == null && evM != null) vw = scoreWin(evM);
    }
    if (showNum) {
      var nTxt = String(i);
      var fs = Math.max(10, gap * 0.42);
      ctx.font = '700 ' + fs.toFixed(1) + 'px ' + NUM_FONT;
      while (fs > 8 && ctx.measureText(nTxt).width > r * 1.5) {
        fs -= 0.5;
        ctx.font = '700 ' + fs.toFixed(1) + 'px ' + NUM_FONT;
      }
      ctx.fillStyle = (i === lastIdx) ? '#ffd24a' : ((m.c === 1) ? '#ffffff' : '#1a1a1a');
      ctx.fillText(nTxt, sx, sy - r * 0.42);
    }
    if (showVal && d) {
      var vf = showNum ? Math.max(9, gap * 0.30) : Math.max(10, gap * 0.42);
      ctx.font = '700 ' + vf.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
      while (vf > 7 && ctx.measureText(vt).width > r * 1.62) {
        vf -= 0.5;
        ctx.font = '700 ' + vf.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
      }
      ctx.fillStyle = (vw == null) ? '#8a8a8a' : rvaColorFor(vw);
      if (m.c === 2) {
                ctx.lineJoin = 'round';
        ctx.lineWidth = Math.max(1.4, vf * 0.22);
        ctx.strokeStyle = 'rgba(0,0,0,.82)';
        ctx.strokeText(vt, sx, showNum ? (sy + r * 0.42) : sy);
      }
      ctx.fillText(vt, sx, showNum ? (sy + r * 0.42) : sy);
    }
  });
  return cv.toDataURL('image/png');
}

function rvaDocxEsc(s) {
  return String(s == null ? '' : s)
    .replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F]/g, '')
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&apos;');
}
function rvaDocxRun(text, o) {
  o = o || {};
  var font = o.font || 'Calibri';
  var rPr = '<w:rPr>' +
    '<w:rFonts w:ascii="' + font + '" w:hAnsi="' + font + '" w:eastAsia="Microsoft YaHei"/>' +
    (o.bold ? '<w:b/>' : '') + (o.italic ? '<w:i/>' : '') +
    (o.color ? '<w:color w:val="' + o.color + '"/>' : '') +
    (o.size ? '<w:sz w:val="' + o.size + '"/><w:szCs w:val="' + o.size + '"/>' : '') +
    '</w:rPr>';
  return '<w:r>' + rPr + '<w:t xml:space="preserve">' + rvaDocxEsc(text) + '</w:t></w:r>';
}
function rvaDocxPara(runs, o) {
  o = o || {};
  var pPr = '<w:pPr>' +
    (o.align ? '<w:jc w:val="' + o.align + '"/>' : '') +
    '<w:spacing w:before="' + (o.spaceBefore == null ? 0 : o.spaceBefore) + '" w:after="' +
      (o.spaceAfter == null ? 80 : o.spaceAfter) + '" w:line="276" w:lineRule="auto"/>' +
    '</w:pPr>';
  var body = (typeof runs === 'string') ? rvaDocxRun(runs, o) : (runs || []).join('');
  return '<w:p>' + pPr + body + '</w:p>';
}
function rvaDocxCell(runs, w, o) {
  o = o || {};
  var tcPr = '<w:tcPr><w:tcW w:w="' + w + '" w:type="dxa"/>' +
    (o.shade ? '<w:shd w:val="clear" w:color="auto" w:fill="' + o.shade + '"/>' : '') +
    '<w:vAlign w:val="center"/></w:tcPr>';
  var body;
  if (typeof runs === 'string') {
    body = rvaDocxPara([rvaDocxRun(runs, { bold: o.bold, color: o.color, size: o.size || 18 })],
                       { align: o.align || 'left', spaceAfter: 0 });
  } else {
    body = rvaDocxPara(runs, { align: o.align || 'left', spaceAfter: 0 });
  }
  return '<w:tc>' + tcPr + body + '</w:tc>';
}
function rvaDocxRow(cells) { return '<w:tr>' + cells.join('') + '</w:tr>'; }
function rvaDocxImage(relId, emu) {
  return '<w:p><w:pPr><w:jc w:val="center"/>' +
    '<w:spacing w:before="60" w:after="120"/></w:pPr><w:r><w:drawing>' +
    '<wp:inline distT="0" distB="0" distL="0" distR="0">' +
    '<wp:extent cx="' + emu + '" cy="' + emu + '"/>' +
    '<wp:docPr id="1" name="Board"/>' +
    '<a:graphic><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/picture">' +
    '<pic:pic><pic:nvPicPr><pic:cNvPr id="1" name="board.png"/><pic:cNvPicPr/></pic:nvPicPr>' +
    '<pic:blipFill><a:blip r:embed="' + relId + '"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>' +
    '<pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="' + emu + '" cy="' + emu + '"/></a:xfrm>' +
    '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom></pic:spPr></pic:pic>' +
    '</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>';
}
function rvaDocxImage2(relId, cx, cy, name, id) {
  return '<w:p><w:pPr><w:jc w:val="center"/>' +
    '<w:spacing w:before="40" w:after="80"/></w:pPr><w:r><w:drawing>' +
    '<wp:inline distT="0" distB="0" distL="0" distR="0">' +
    '<wp:extent cx="' + cx + '" cy="' + cy + '"/>' +
    '<wp:docPr id="' + id + '" name="' + name + '"/>' +
    '<a:graphic><a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/picture">' +
    '<pic:pic><pic:nvPicPr><pic:cNvPr id="' + id + '" name="' + name + '"/><pic:cNvPicPr/></pic:nvPicPr>' +
    '<pic:blipFill><a:blip r:embed="' + relId + '"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>' +
    '<pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="' + cx + '" cy="' + cy + '"/></a:xfrm>' +
    '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom></pic:spPr></pic:pic>' +
    '</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>';
}
function rvaDocxSectionPortrait() {
  return '<w:p><w:pPr><w:sectPr><w:pgSz w:w="11906" w:h="16838"/>' +
    '<w:pgMar w:top="1134" w:right="1134" w:bottom="1134" w:left="1134" ' +
    'w:header="720" w:footer="720" w:gutter="0"/></w:sectPr></w:pPr></w:p>';
}
function rvaDocxPageBreak() {
  return '<w:p><w:r><w:br w:type="page"/></w:r></w:p>';
}

function rvaCrc32(u8) {
  if (!rvaCrc32.tbl) {
    var t = new Uint32Array(256);
    for (var n = 0; n < 256; n++) {
      var c = n;
      for (var k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320 ^ (c >>> 1)) : (c >>> 1);
      t[n] = c >>> 0;
    }
    rvaCrc32.tbl = t;
  }
  var crc = 0xFFFFFFFF;
  for (var i = 0; i < u8.length; i++) crc = rvaCrc32.tbl[(crc ^ u8[i]) & 0xFF] ^ (crc >>> 8);
  return (crc ^ 0xFFFFFFFF) >>> 0;
}
function rvaZipStore(files) {
  var enc = new TextEncoder();
  var now = new Date();
  var dosTime = ((now.getHours() << 11) | (now.getMinutes() << 5) | (now.getSeconds() >> 1)) & 0xFFFF;
  var dosDate = (((now.getFullYear() - 1980) << 9) | ((now.getMonth() + 1) << 5) | now.getDate()) & 0xFFFF;
  var parts = [], central = [], offset = 0;
  files.forEach(function (f) {
    var name = enc.encode(f.name);
    var data = f.data;
    var crc = rvaCrc32(data);
    var lh = new Uint8Array(30 + name.length);
    var dv = new DataView(lh.buffer);
    dv.setUint32(0, 0x04034b50, true);
    dv.setUint16(4, 20, true);
    dv.setUint16(6, 0x0800, true);
    dv.setUint16(8, 0, true);
    dv.setUint16(10, dosTime, true);
    dv.setUint16(12, dosDate, true);
    dv.setUint32(14, crc, true);
    dv.setUint32(18, data.length, true);
    dv.setUint32(22, data.length, true);
    dv.setUint16(26, name.length, true);
    dv.setUint16(28, 0, true);
    lh.set(name, 30);
    parts.push(lh, data);

    var ch = new Uint8Array(46 + name.length);
    var cv = new DataView(ch.buffer);
    cv.setUint32(0, 0x02014b50, true);
    cv.setUint16(4, 20, true);
    cv.setUint16(6, 20, true);
    cv.setUint16(8, 0x0800, true);
    cv.setUint16(10, 0, true);
    cv.setUint16(12, dosTime, true);
    cv.setUint16(14, dosDate, true);
    cv.setUint32(16, crc, true);
    cv.setUint32(20, data.length, true);
    cv.setUint32(24, data.length, true);
    cv.setUint16(28, name.length, true);
    cv.setUint16(30, 0, true);
    cv.setUint16(32, 0, true);
    cv.setUint16(34, 0, true);
    cv.setUint16(36, 0, true);
    cv.setUint32(38, 0, true);
    cv.setUint32(42, offset, true);
    ch.set(name, 46);
    central.push(ch);
    offset += lh.length + data.length;
  });
  var cdSize = central.reduce(function (a, b) { return a + b.length; }, 0);
  var eocd = new Uint8Array(22);
  var ev = new DataView(eocd.buffer);
  ev.setUint32(0, 0x06054b50, true);
  ev.setUint16(8, files.length, true);
  ev.setUint16(10, files.length, true);
  ev.setUint32(12, cdSize, true);
  ev.setUint32(16, offset, true);
  var all = parts.concat(central, [eocd]);
  var total = all.reduce(function (a, b) { return a + b.length; }, 0);
  var out = new Uint8Array(total), ptr = 0;
  all.forEach(function (p) { out.set(p, ptr); ptr += p.length; });
  return out;
}
function rvaU8FromDataUrl(url) {
  var p = String(url || '').indexOf('base64,');
  if (p < 0) return new Uint8Array(0);
  var bin = atob(String(url).slice(p + 7));
  var u = new Uint8Array(bin.length);
  for (var i = 0; i < bin.length; i++) u[i] = bin.charCodeAt(i) & 0xFF;
  return u;
}
function rvaB64FromU8(u8) {
  var CH = 8192, out = '';
  for (var i = 0; i < u8.length; i += CH) {
    out += String.fromCharCode.apply(null, u8.subarray(i, Math.min(u8.length, i + CH)));
  }
  return btoa(out);
}

function rvaMoverVal(d, m) {
  if (!d || !m) return { wr: null, ev: null };
  var wrB = (typeof d.wr === 'number' && isFinite(d.wr)) ? d.wr : null;
  var evB = (typeof d.ev === 'number' && isFinite(d.ev)) ? d.ev : null;
  return { wr: (wrB == null) ? null : (m.c === 1 ? wrB : 1 - wrB),
           ev: (evB == null) ? null : (m.c === 1 ? evB : -evB) };
}
function rvaWinTxt(wr) { return (wr == null) ? '-' : (Math.round(wr * 1000) / 10).toFixed(1) + '%'; }

var RENJU_OPENINGS = [
  { id: 'D1',  zh: '寒星', en: 'Kansei',   dir: 0, v2: [0, 1], v3: [0, 2] },
  { id: 'D2',  zh: '溪月', en: 'Keigetsu', dir: 0, v2: [0, 1], v3: [1, 2] },
  { id: 'D3',  zh: '疏星', en: 'Sosei',    dir: 0, v2: [0, 1], v3: [2, 2] },
  { id: 'D4',  zh: '花月', en: 'Kagetsu',  dir: 0, v2: [0, 1], v3: [1, 1] },
  { id: 'D5',  zh: '残月', en: 'Zangetsu', dir: 0, v2: [0, 1], v3: [2, 1] },
  { id: 'D6',  zh: '雨月', en: 'Ugetsu',   dir: 0, v2: [0, 1], v3: [1, 0] },
  { id: 'D7',  zh: '金星', en: 'Kinsei',   dir: 0, v2: [0, 1], v3: [2, 0] },
  { id: 'D8',  zh: '松月', en: 'Shogetsu', dir: 0, v2: [0, 1], v3: [0, -1] },
  { id: 'D9',  zh: '丘月', en: 'Kyugetsu', dir: 0, v2: [0, 1], v3: [1, -1] },
  { id: 'D10', zh: '新月', en: 'Shingetsu',dir: 0, v2: [0, 1], v3: [2, -1] },
  { id: 'D11', zh: '瑞星', en: 'Zuisei',   dir: 0, v2: [0, 1], v3: [0, -2] },
  { id: 'D12', zh: '山月', en: 'Sangetsu', dir: 0, v2: [0, 1], v3: [1, -2] },
  { id: 'D13', zh: '游星', en: 'Yusei',    dir: 0, v2: [0, 1], v3: [2, -2] },
  { id: 'I1',  zh: '长星', en: 'Chosei',   dir: 1, v2: [1, 1], v3: [2, 2] },
  { id: 'I2',  zh: '峡月', en: 'Kyogetsu', dir: 1, v2: [1, 1], v3: [2, 1] },
  { id: 'I3',  zh: '恒星', en: 'Kousei',   dir: 1, v2: [1, 1], v3: [2, 0] },
  { id: 'I4',  zh: '水月', en: 'Suigetsu', dir: 1, v2: [1, 1], v3: [2, -1] },
  { id: 'I5',  zh: '流星', en: 'Ryusei',   dir: 1, v2: [1, 1], v3: [2, -2] },
  { id: 'I6',  zh: '云月', en: 'Ungetsu',  dir: 1, v2: [1, 1], v3: [1, 0] },
  { id: 'I7',  zh: '浦月', en: 'Uragetsu', dir: 1, v2: [1, 1], v3: [1, -1] },
  { id: 'I8',  zh: '岚月', en: 'Rangetsu', dir: 1, v2: [1, 1], v3: [1, -2] },
  { id: 'I9',  zh: '银月', en: 'Gingetsu', dir: 1, v2: [1, 1], v3: [0, -1] },
  { id: 'I10', zh: '明星', en: 'Myojo',    dir: 1, v2: [1, 1], v3: [0, -2] },
  { id: 'I11', zh: '斜月', en: 'Shagetsu', dir: 1, v2: [1, 1], v3: [-1, -1] },
  { id: 'I12', zh: '名月', en: 'Meigetsu', dir: 1, v2: [1, 1], v3: [-1, -2] },
  { id: 'I13', zh: '彗星', en: 'Suisei',   dir: 1, v2: [1, 1], v3: [-2, -2] }
];
var RVA_OPEN_HUES = [0,12,24, 86,96,106,116,126,136,146,156,166,176,186,196,206,216,226,236,246,256,266,276, 290,310,330];
var RENJU_TF = [[1,0,0,1],[0,-1,1,0],[-1,0,0,-1],[0,1,-1,0],
                [-1,0,0,1],[1,0,0,-1],[0,1,1,0],[0,-1,-1,0]];
function rvaOpeningInfo(moves) {
  if (!moves || moves.length < 3) return null;
  var b1 = moves[0], w2 = moves[1], b3 = moves[2];
  if (!b1 || !w2 || !b3 || b1.c !== 1 || w2.c !== 2 || b3.c !== 1) return null;
  var u2 = w2.x - b1.x, t2 = b1.y - w2.y;     var u3 = b3.x - b1.x, t3 = b1.y - b3.y;
  for (var i = 0; i < RENJU_OPENINGS.length; i++) {
    var o = RENJU_OPENINGS[i];
    for (var k = 0; k < RENJU_TF.length; k++) {
      var mtx = RENJU_TF[k];
      if (mtx[0] * o.v2[0] + mtx[1] * o.v2[1] === u2 &&
          mtx[2] * o.v2[0] + mtx[3] * o.v2[1] === t2 &&
          mtx[0] * o.v3[0] + mtx[1] * o.v3[1] === u3 &&
          mtx[2] * o.v3[0] + mtx[3] * o.v3[1] === t3) return o;
    }
  }
  return null;
}
function rvaOpeningText(en) {
  if (!G.moves || G.moves.length < 3) {
    return en ? 'Opening: fewer than 3 moves, cannot identify an official 26 opening.'
              : '开局判定：不足 3 手，无法判定是否官方 26 开局。';
  }
  var o = rvaOpeningInfo(G.moves);
  if (!o) {
    return en ? 'Opening: the first 3 moves are not an official 26 opening.'
              : '开局判定：前 3 手不是官方26开局。';
  }
  return en
    ? 'Opening: the first 3 moves form the official 26 opening "' + o.en + '" (' +
      (o.dir ? 'Indirect ' : 'Direct ') + o.id + ').'
    : '开局判定：前 3 手构成官方 26 开局「' + o.zh + '」（' + (o.dir ? '斜止 ' : '直止 ') + o.id + '）。';
}
function rvaLogOpening(en) {
  var box = rvaEl('rvaLog');
  if (!box) return;
  var div = document.createElement('div');
  div.className = 'rva-log-line open';
  var o = rvaOpeningInfo(G.moves);
  var lead = null, l2 = null;
  if (o) {
    var pre, rest, close, tail;
    if (en) {
      pre = 'Opening: ';
      rest = 'the first 3 moves form the official 26 opening "';
      close = '"';
      tail = '(' + (o.dir ? 'Indirect ' : 'Direct ') + o.id + ').';
    } else {
      pre = '开局判定：';
      rest = '前 3 手构成官方 26 开局「';
      close = '」';
      tail = '（' + (o.dir ? '斜止 ' : '直止 ') + o.id + '）。';
    }
        lead = document.createElement('span');
    lead.className = 'rva-open-lead';
    lead.textContent = pre;
    div.appendChild(lead);
    div.appendChild(document.createTextNode(rest));
    var sp = document.createElement('span');
    sp.className = 'rva-open-name';
    var idx = RENJU_OPENINGS.indexOf(o);
    var hue = (idx >= 0 && typeof RVA_OPEN_HUES[idx] === 'number') ? RVA_OPEN_HUES[idx] : 220;
    sp.style.setProperty('--oph', String(hue));
    sp.textContent = en ? o.en : o.zh;
    div.appendChild(sp);
    div.appendChild(document.createTextNode(close));
        l2 = document.createElement('span');
    l2.className = 'rva-open-l2';
    l2.textContent = tail;
    div.appendChild(l2);
  } else {
    div.textContent = rvaOpeningText(en);
  }
  box.appendChild(div);
    if (lead && l2) {
    try {
      var lw = lead.getBoundingClientRect().width;
      if (lw > 0) l2.style.paddingLeft = Math.round(lw) + 'px';
    } catch (eAl) {}
  }
  while (box.children.length > 200) box.removeChild(box.firstChild);
  box.scrollTop = box.scrollHeight;
}
function rvaOpeningLogSync() {
  var key = '';
  if (G.moves && G.moves.length >= 3) {
    key = G.moves.slice(0, 3).map(function (m) { return m.x + ',' + m.y + ',' + m.c; }).join('|');
  }
  if (key === RVA._openKey) return;
  RVA._openKey = key;
  if (!key) return;
  try { rvaLogOpening(S.lang === 'en'); } catch (e) {}
}


var BATCH_KEY = 'gbcalc.rva.batch.v1';
var BATCH_GRP_KEY = 'gbcalc.rva.batch.groups.v1';   var BATCH_LIMIT = 50000;                          var BATCH = {
  open: false, hist: false, items: [], sel: {}, anchor: '',
  running: false, pause: false, paused: false,
  cur: null, curHist: null,
  histItems: [], histSel: {}, histExportQueue: [], histActionQueue: null, histFilter: 'all',
  srcFilter: 'all',    edit: null,            groups: [],          penOn: false, penGrp: '', curGrp: '',     dragIds: [], dragDone: false, dragging: false, dragOut: false, dragHist: false,
  histJsonQueue: [], histJsonAcc: [], histJsonTitle: '',
  trainerSync: false, trainerQ: [], trainerCur: null,
  exportQueue: null, _init: false, sessName: '', sessDate: '', _boardT: 0,
  codeOpen: false, lastClipText: '', lastClipAt: 0, trainerInsert: 0, userNav: false,
  histPendingView: null,
    fileOpen: {}, dateOpen: {}
};

function batchEsc(s) {
  return String(s == null ? '' : s).replace(/&/g, '&amp;').replace(/</g, '&lt;')
    .replace(/>/g, '&gt;').replace(/"/g, '&quot;');
}
function batchPad(n) { return (n < 10 ? '0' : '') + n; }
function batchDate(d) {
  d = d || new Date();
  return d.getFullYear() + '-' + batchPad(d.getMonth() + 1) + '-' + batchPad(d.getDate());
}
function batchNowName() {
  var d = new Date();
  return String(d.getFullYear()) + '-' + batchPad(d.getMonth() + 1) + '-' + batchPad(d.getDate()) + '_' +
    batchPad(d.getHours()) + batchPad(d.getMinutes());
}
function batchAutoName() {
  var base = batchNowName(), name = base, i = 1;
  function taken(x) {
    for (var k = 0; k < BATCH.items.length; k++) if (BATCH.items[k].name === x) return true;
    for (var h = 0; h < BATCH.histItems.length; h++) {
      if (String(BATCH.histItems[h].name || '').replace(/\.tsv$/i, '') === x) return true;
    }
    return false;
  }
  while (taken(name)) { name = base + '(' + i + ')'; i++; }
  return name;
}
function batchItemRunning(it) {
  if (it && it.running) return true;
  try {
    var j = rvaJobAnyForItem(it);
    return !!(j && j.run && !j.stop);
  } catch (e) { return false; }
}
function batchStatusChip(it) {
    if (BATCH.trainerCard) return '';
  var st = batchItemRunning(it) ? 'run' : ((it && it.analyzed) ? 'an' : 'un');
  var txt = st === 'run' ? (S.lang === 'en' ? 'Analyzing' : '分析中')
    : (st === 'an' ? (S.lang === 'en' ? 'Analyzed' : '已分析')
                   : (S.lang === 'en' ? 'Pending' : '未分析'));
  return '<span class="bp-chip ' + st + '">' + txt + '</span>';
}
function batchLimitName(s) {
  s = String(s == null ? '' : s).replace(/[\r\n\t]+/g, ' ').trim();
  var cjk = (s.match(/[\u3400-\u9fff]/g) || []).length;
  var max = cjk > 0 ? 30 : 35;
  if (s.length > max) s = s.slice(0, max);
  if (cjk > 20) {
    var seen = 0, cut = s.length;
    for (var i = 0; i < s.length; i++) {
      if (/[\u3400-\u9fff]/.test(s.charAt(i)) && ++seen > 20) { cut = i; break; }
    }
    s = s.slice(0, cut);
  }
  return s.trim() || batchNowName();
}
function batchNewId() { return 'b' + Date.now().toString(36) + Math.random().toString(36).slice(2, 7); }
function batchUniqueName(nm) {
  var base = String(nm || '').replace(/-\d+$/, '');
  var name = nm, i = 2;
  function taken(x) {
    for (var k = 0; k < BATCH.items.length; k++) if (BATCH.items[k].name === x) return true;
    return false;
  }
  while (taken(name)) { name = batchLimitName(base + '-' + i); i++; }
  return name;
}
function batchNewBlock(txt) {
  var b = document.createElement('div');
  b.className = 'bp-cb';
  b.setAttribute('contenteditable', 'true');
  b.textContent = txt || '';
  return b;
}
function batchFocusBlock(blk) {
  var codeIn = rvaEl('bpCodeIn');
  if (!codeIn) return;
  if (!blk || blk.parentNode !== codeIn) blk = codeIn.lastElementChild;
  if (!blk) { blk = batchNewBlock(''); codeIn.appendChild(blk); }
  try { codeIn.focus(); } catch (e0) {}
  try {
    var rg = document.createRange();
    rg.selectNodeContents(blk);
    rg.collapse(false);
    var sel = window.getSelection();
    sel.removeAllRanges();
    sel.addRange(rg);
  } catch (e1) {}
}
function batchMoves(it) {
  if (it && it._mv) return it._mv;
  var mv = [];
  try { mv = parseCode(it && it.code ? it.code : '') || []; } catch (e) {}
  if (it) it._mv = mv;
  return mv;
}
function batchMovesObj(it) {
  return batchMoves(it).map(function (m) {
    return { x: m[0], y: m[1], c: m[2] };
  });
}
function batchCoordParse(s) {
  var m = /^([a-oA-O])\s*(\d{1,2})$/.exec(String(s || '').trim());
  if (!m) return null;
  var x = m[1].toLowerCase().charCodeAt(0) - 97;
  var y = N - parseInt(m[2], 10);
  if (x < 0 || x >= N || y < 0 || y >= N) return null;
  return [x, y];
}
function batchCodeOf(it) { return (it && it.code) || ''; }
function batchFileBase(it) {
  return String(it.name || 'position').replace(/[\\\/:*?"<>|]+/g, '_').slice(0, 90) || 'position';
}
function batchRuleVal(it) {
  var r = (it && typeof it === 'object') ? it.rule : it;
  return (r === 0 || r === 1 || r === 2) ? (r | 0) : null;
}
function batchRuleName(rule) {
  var r = batchRuleVal(rule);
    var n = (typeof RVA_I18N !== 'undefined' && RVA_I18N[S.lang]) || I18N[S.lang] || {};
  if (r === 1) return n.ruleLong || '长连不赢';
  if (r === 2) return n.ruleRenju || '有禁手';
  return n.ruleFree || '无禁手';
}
function batchRuleFromText(s) {
  var t = String(s == null ? '' : s).toLowerCase();
  if (/有禁手|renju/.test(t)) return 2;
  if (/长连|overline/.test(t)) return 1;
  if (/无禁手|free/.test(t)) return 0;
  var n = parseInt(t, 10);
  return (n === 0 || n === 1 || n === 2) ? n : null;
}
function batchRuleClass(r) {
  r = batchRuleVal(r);
  return r === 1 ? 'long' : (r === 2 ? 'renju' : 'free');
}
function batchIsTrainerItem(it) {
  return !!(it && (it._trainerHist || /^Trainer-/i.test(String(it.name || ''))));
}
function batchRuleKnown(it) {
  return !!(it && (it.analyzed || it.ruleDefined || batchIsTrainerItem(it)));
}
function batchVisibleItem(it) {
  return !BATCH.trainerOnly || batchIsTrainerItem(it);
}
function batchHasTrainerHist(h) {
  if (!h) return true;
  var nm = String(h.name || '').replace(/\.(tsv|sgf)$/i, '');
  for (var i = 0; i < BATCH.items.length; i++) {
    var it = BATCH.items[i];
    if (it._trainerHist && it._histDate === h.date && it._histFile === h.name) return true;
    if (batchNameKey(it.name) === batchNameKey(nm)) return true;
  }
  return false;
}
function batchSyncTrainerHist() {
    var p = rvaEl('rvaBatchP');
  var panelOn = !!(p && p.offsetParent !== null);
  if (!HOST || BATCH.hist || (!BATCH.open && !panelOn)) return;
  BATCH.trainerSync = true; BATCH.trainerQ = []; BATCH.trainerCur = null;
  try { tellHost({ type: 'batchHistList' }); } catch (e) {}
}
function batchTrainerSyncNext() {
  if (!BATCH.trainerSync) return;
  if (!BATCH.trainerQ.length) {
    BATCH.trainerSync = false; BATCH.trainerCur = null;
    var p0 = rvaEl('rvaBatchP');
    var panelOn0 = !!(p0 && p0.offsetParent !== null);
    if ((BATCH.open || panelOn0) && !BATCH.hist) { batchSave(); batchRender(); batchStartBtn(); }
    return;
  }
  var h = BATCH.trainerQ.shift();
  BATCH.trainerCur = { date: h.date, name: h.name };
  try { tellHost({ type: 'batchHistRead', date: h.date, name: h.name }); } catch (e) {}
}
function batchRuleText(it) {
  var r = batchRuleVal(it);
  if (r == null) r = batchRuleVal(+S.rule);
  return batchRuleName(r == null ? 0 : r);
}
function batchOpeningText(it) {
  var o = null;
  try { o = rvaOpeningInfo(batchMovesObj(it)); } catch (e) {}
  if (!o) return '-';
  var nm = S.lang === 'en' ? o.en : o.zh;
  return nm + (S.lang === 'en' ? ' (' : '（') +
    (o.dir ? (S.lang === 'en' ? 'Indirect ' : '斜止 ') : (S.lang === 'en' ? 'Direct ' : '直止 ')) +
    o.id + (S.lang === 'en' ? ')' : '）');
}
function batchSave() {
  try {
    var arr = BATCH.items.slice(0, BATCH_LIMIT).map(function (it) {
      return { id: it.id, name: it.name, code: it.code, res: it.res || null,
               analyzed: !!it.analyzed, rule: batchRuleVal(it), ruleDefined: !!it.ruleDefined,
               _trainerHist: !!it._trainerHist, _histFile: it._histFile || '',
               _histDate: it._histDate || '',
               _file: it._file || '', _group: !!it._group, _grp: it._grp || '',
               created: it.created || Date.now(), date: it.date || '' };
    });
    localStorage.setItem(BATCH_KEY, JSON.stringify(arr));
        try {
      localStorage.setItem(BATCH_GRP_KEY, JSON.stringify({
        groups: (BATCH.groups || []).slice(0, 200), pen: BATCH.penGrp || '', penOn: !!BATCH.penOn,
        cur: BATCH.curGrp || ''
      }));
    } catch (eg) {}
  } catch (e) {}
}
function batchLoadPref() {
  try {
    var arr = JSON.parse(localStorage.getItem(BATCH_KEY) || '[]');
    if (!Array.isArray(arr)) return;
    arr.slice(0, BATCH_LIMIT).forEach(function (o) {
      if (!o || !o.code) return;
      var mv = [];
      try { mv = parseCode(o.code) || []; } catch (e) {}
      if (!mv.length) return;
      var rr = (o.rule === 0 || o.rule === 1 || o.rule === 2) ? o.rule
        : ((+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0);
      BATCH.items.push({ id: o.id || batchNewId(), name: batchLimitName(o.name || batchNowName()),
        code: o.code, _mv: mv, res: o.res || null, analyzed: !!o.analyzed, rule: rr,
        ruleDefined: (o.ruleDefined !== undefined) ? !!o.ruleDefined
          : /^\d{4}-\d{2}-\d{2}_\d{4}/.test(String(o.name || '')),
        _trainerHist: !!o._trainerHist,
        _histFile: o._histFile || '', _histDate: o._histDate || '',
        _file: o._file || '', _group: !!o._group, _grp: o._grp || o._file || '',
        created: +o.created || Date.now(), date: o.date || '' });
    });
        BATCH.items.sort(function (a, b) { return (+b.created || 0) - (+a.created || 0); });
        try {
      var g = JSON.parse(localStorage.getItem(BATCH_GRP_KEY) || '{}');
      if (g && Array.isArray(g.groups)) {
        BATCH.groups = g.groups.filter(function (x) { return typeof x === 'string' && x; }).slice(0, 200);
      }
      if (g && typeof g.pen === 'string') BATCH.penGrp = g.pen;
      if (g && typeof g.penOn === 'boolean') BATCH.penOn = g.penOn && !!g.pen;
            if (g && typeof g.cur === 'string') BATCH.curGrp = g.cur;
      else if (BATCH.penGrp) BATCH.curGrp = BATCH.penGrp;
    } catch (eg2) {}
        BATCH.items.forEach(function (it) {
      if (it._grp) return;         if (it._file && it._group && BATCH.groups.indexOf(it._file) < 0) BATCH.groups.push(it._file);
    });
  } catch (e) {}
}
function batchCsvCell(v) {
  var s = String(v == null ? '' : v);
  if (/[",\r\n]/.test(s)) return '"' + s.replace(/"/g, '""') + '"';
  return s;
}
function batchSepLine(cells, sep) {
  return sep === '\t' ? cells.join('\t') : cells.map(batchCsvCell).join(',');
}
function batchTable(it) {
  var en = S.lang === 'en';
  var mv = batchMoves(it);
  var n = mv.length;
  var rows = [];
    rows.push([
    en ? 'Name' : '局名', String(it.name || '').replace(/[\t\r\n]+/g, ' '),
    en ? 'Opening' : '开局', batchOpeningText(it),
    en ? 'Moves' : '手数', n,
    en ? 'Rule' : '规则', batchRuleText(it),
    en ? 'Status' : '状态', it.analyzed ? (en ? 'Analyzed' : '已分析') : (en ? 'Pending' : '未分析')
  ]);
    rows.push(en ? ['No.', 'Side', 'Move', 'Win %', 'Eval', 'Change', 'Analysis']
               : ['手数', '颜色', '坐标', '胜率', '分数', '动态变化', '详细分析']);
  var prev = {};
  for (var i = 0; i < n; i++) {
    var m = mv[i], c = m[2], d = it.res && it.res[i + 1];
    var wr = null, ev = null, depth = 0, nodes = 0, pv = '';
    if (d) {
      if (typeof d.wr === 'number' && isFinite(d.wr)) wr = (c === 1 ? d.wr : 1 - d.wr);
      if (typeof d.ev === 'number' && isFinite(d.ev)) ev = (c === 1 ? d.ev : -d.ev);
      depth = +d.depth || 0; nodes = +d.nodes || 0; pv = d.pv || '';
    }
    var chg = '—';
    if (wr != null && prev[c] && prev[c].wr != null) {
      var dwr = wr - prev[c].wr;
      var dev = (ev != null && prev[c].ev != null) ? (ev - prev[c].ev) : null;
      var tag = dwr >= 0.05 ? (en ? 'Good' : '好棋')
        : dwr <= -0.15 ? (en ? 'Blunder' : '失误')
        : dwr <= -0.05 ? (en ? 'Inaccuracy' : '疑问手')
        : (en ? 'Steady' : '平稳');
      var bits = [(en ? 'Win ' : '胜率 ') + (dwr >= 0 ? '+' : '') + (dwr * 100).toFixed(1) + '%'];
      if (dev != null) bits.push((en ? 'Eval ' : '分数 ') + (dev >= 0 ? '+' : '') + Math.round(dev));
      bits.push(tag);
      chg = bits.join(' · ');
    }
    if (wr != null) prev[c] = { wr: wr, ev: ev };
    var ana;
    if (!d) ana = en ? 'Not analyzed' : '未分析';
    else {
      var ab = [];
      if (depth) ab.push('d' + depth);
      if (nodes) ab.push(rvaFmtNodes(nodes));
      if (pv) ab.push(pv);
      ana = ab.length ? ab.join(' · ') : (en ? 'Analyzed' : '已分析');
    }
    var wrTxt = (wr == null) ? '-' : (Math.round(wr * 10000) / 100).toFixed(2) + '%';
    var evTxt = (ev == null) ? '-' : scoreTxt(ev).replace(/^\+/, '');
    rows.push([i + 1, c === 1 ? (en ? 'B' : '黑') : (en ? 'W' : '白'),
      coordName(m[0], m[1]).toUpperCase(), wrTxt, evTxt, chg, ana]);
  }
  return rows;
}
function batchSrcOf(it) {
  if (it && (it.src === 'trainer' || it.src === 'review' || it.src === 'code')) return it.src;
  if (it && (it._file || it._fromCode)) return 'code';
  if (batchIsTrainerItem(it)) return 'trainer';
  if (RVA_MODE) return 'review';
  return 'trainer';
}
function batchTsv(it) {
  var src = batchSrcOf(it);
  var grp = String((it && (it._file || it._srcFile || it.file)) || '').replace(/[\r\n\t]/g, ' ');
  return batchTable(it).map(function (r) { return batchSepLine(r, '\t'); }).join('\n') +
    '\n#METER_SRC:' + src + '\n#METER_FILE:' + grp + '\n';
}
function batchCsv(it) {
  return batchTable(it).map(function (r) { return batchSepLine(r, ','); }).join('\n') + '\n';
}
function batchSplitCsvLine(line) {
  var out = [], cur = '', q = false;
  for (var i = 0; i < line.length; i++) {
    var ch = line.charAt(i);
    if (q) {
      if (ch === '"') {
        if (line.charAt(i + 1) === '"') { cur += '"'; i++; }
        else q = false;
      } else cur += ch;
    } else if (ch === '"') q = true;
    else if (ch === ',') { out.push(cur); cur = ''; }
    else cur += ch;
  }
  out.push(cur);
  return out;
}
function batchParseTsv(text, fallbackName) {
  var raw = String(text || '').replace(/^\uFEFF/, '');
    var sep = raw.indexOf('\t') >= 0 ? '\t' : (raw.indexOf(',') >= 0 ? ',' : '\t');
  var lines = raw.split(/\r?\n/);
  var rows = lines.map(function (l) {
    return sep === ',' ? batchSplitCsvLine(l) : l.split('\t');
  });
  var meta = { name: '', status: '', code: '', res: null, rule: null };
  var sm = /#METER_SRC:([a-z]+)/i.exec(raw), fm = /#METER_FILE:([^\r\n]*)/.exec(raw);
  meta.src = sm ? sm[1].toLowerCase() : '';
  meta.file = fm ? fm[1].trim() : '';
  var headerAt = -1, cols = {};
  function tKey(x) { return String(x || '').trim().toLowerCase(); }
  for (var i = 0; i < rows.length; i++) {
    if (!rows[i].join('').trim()) continue;
    var p = rows[i];
        for (var k = 0; k + 1 < p.length; k += 2) {
      var key = (p[k] || '').trim(), val = (p[k + 1] || '').trim();
      if (/^(局名|name)$/i.test(key)) meta.name = val;
      else if (/^(状态|status)$/i.test(key)) meta.status = val;
      else if (/^(代码|code)$/i.test(key)) meta.code = val;
      else if (/^(规则|rule)$/i.test(key)) meta.rule = batchRuleFromText(val);
      else if (/^(结果|result)$/i.test(key)) {
        try { meta.res = JSON.parse(p.slice(k + 1).join(sep)); } catch (e) {}
      }
    }
    var cells = p.map(function (x) { return String(x || '').trim(); });
    var lower = cells.map(tKey);
    var hasIdx = cells.some(function (x) { return /^(手数|no\.?|#$)/i.test(x); });
    var hasWr = cells.some(function (x) { return /^(胜率|win\s*%?|winrate)$/i.test(x); });
    var hasCoord = cells.some(function (x) { return /^(坐标|coord|move)$/i.test(x); });
        if (!hasIdx && lower[0] === 'move' && /^(coord|坐标)$/.test(lower[1] || '')) {
      hasIdx = true; hasCoord = true;
    }
    if (hasIdx && hasWr && hasCoord) {
      headerAt = i; cols = {};
      cells.forEach(function (x, ci) {
        var t = tKey(x);
        if (/^(手数|no\.?|#$)/.test(t)) cols.idx = ci;
        else if (/^(颜色|走子|side)$/.test(t)) cols.side = ci;
        else if (/^(坐标|coord|move)$/.test(t)) {
          if (cols.coord == null && !(ci === 0 && t === 'move')) cols.coord = ci;
        }
        else if (/^(胜率|win\s*%?|winrate)$/.test(t)) cols.wr = ci;
        else if (/^(分数|eval)/.test(t)) cols.ev = ci;
        else if (/^(动态变化|动态|change)/.test(t)) cols.chg = ci;
        else if (/^(详细分析|详细|analysis)/.test(t)) cols.ana = ci;
        else if (/^(深度|depth)/.test(t)) cols.depth = ci;
        else if (/^(节点|nodes)/.test(t)) cols.nodes = ci;
        else if (/^(最佳着|最佳|best|pv)/.test(t)) cols.pv = ci;
      });
      if (cols.idx == null) cols.idx = 0;
      if (cols.coord == null) cols.coord = 1;
      if (cols.wr == null) cols.wr = 2;
      break;
    }
  }
  function num(v) {
    var m = /([\d.]+)\s*([KMG]?)/i.exec(String(v || ''));
    if (!m) return 0;
    var n = parseFloat(m[1]);
    if (!isFinite(n)) return 0;
    var u = (m[2] || '').toUpperCase();
    return Math.round(n * ({ K: 1e3, M: 1e6, G: 1e9 }[u] || 1));
  }
  var moves = [], res = meta.res && typeof meta.res === 'object' ? meta.res : {};
  if (headerAt >= 0) {
    for (var r = headerAt + 1; r < rows.length; r++) {
      if (!rows[r].join('').trim()) continue;
      var q = rows[r];
      var idx = parseInt(String(q[cols.idx] || '').trim(), 10);
      if (!(idx > 0)) continue;
      var sideTxt = (cols.side != null ? String(q[cols.side] || '') : '').trim();
      var c = /白|white|^w$/i.test(sideTxt) ? 2 : (/黑|black|^b$/i.test(sideTxt) ? 1 : (idx % 2 ? 1 : 2));
      var xy = batchCoordParse(cols.coord != null ? q[cols.coord] : '');
      if (xy) moves.push({ x: xy[0], y: xy[1], c: c });
      var wrS = String(cols.wr != null ? (q[cols.wr] || '') : '').replace('%', '').trim();
      var wr = parseFloat(wrS);
      if (!isFinite(wr)) continue;
      var evS = cols.ev != null ? String(q[cols.ev] || '').trim() : '';
      var ev = parseFloat(evS.replace(/[^0-9+\-.]/g, ''));
      var dep = cols.depth != null ? (parseInt(q[cols.depth], 10) || 0) : 0;
      var nod = cols.nodes != null ? num(q[cols.nodes]) : 0;
      var pv = cols.pv != null ? String(q[cols.pv] || '').trim() : '';
      if (cols.ana != null) {
        var ana = String(q[cols.ana] || '').trim();
        var am = /d\s*(\d+)/i.exec(ana);
        if (am) dep = parseInt(am[1], 10) || dep;
        var nm = /(\d+(?:\.\d+)?)\s*([KMG])\b/i.exec(ana);
        if (nm) nod = num(nm[0]);
        var segs = ana.split(/\s*·\s*/);
        if (segs.length >= 3) pv = segs.slice(2).join(' · ');
        else if (segs.length === 2 && !/^d/i.test(segs[1])) pv = segs[1];
      }
      var chg = cols.chg != null ? String(q[cols.chg] || '') : '';
      var quality = '';
      if (/好棋|good|best/i.test(chg)) quality = 'best';
      else if (/失误|blunder/i.test(chg)) quality = 'blunder';
      else if (/疑问|inacc/i.test(chg)) quality = 'inacc';
      else if (/平稳|steady|fine/i.test(chg)) quality = 'good';
      res[idx] = { i: idx, wr: wr / 100, ev: isFinite(ev) ? ev : 0, evTxt: evS || '-',
        depth: dep, nodes: nod, pv: pv, quality: quality };
    }
  }
  if (!Object.keys(res).length) res = null;
  var code = meta.code;
  var mv = [];
  if (code) { try { mv = parseCode(code) || []; } catch (e2) {} }
  if (!mv.length && moves.length) {
    try { code = movesToCode(moves); } catch (e3) {}
    try { mv = parseCode(code) || []; } catch (e4) {}
  }
  if (!mv.length) return null;
  var analyzed = !!res || /已分析|analyzed/i.test(meta.status);
  return { name: batchLimitName(meta.name || fallbackName || batchNowName()), code: code,
    _mv: mv, res: res, analyzed: analyzed, rule: meta.rule,
    ruleDefined: meta.rule != null,
    src: meta.src || '', _srcFile: meta.file || '',
    created: Date.now(), date: batchDate() };
}
function batchCodesFromTxt(text) {
  var out = [];
  String(text || '').replace(/^\uFEFF/, '').split(/\s+/).forEach(function (seg) {
    if (!seg) return;
            splitCodeGames(seg).forEach(function (g0) {
      var seg2 = batchSanitizeCode(g0, false);
      if (!seg2) return;
      var mv = [];
      try { mv = parseCode(seg2) || []; } catch (e) {}
            if (mv.length >= 5) out.push(seg2);
    });
  });
  return out;
}
function batchJsonTokensToCode(list) {
  if (!Array.isArray(list)) return '';
  var out = '', seen = {}, re = /^\s*([a-o])(\d{1,2})\s*(?:[,:]\s*[12])?\s*$/i;
  for (var i = 0; i < list.length; i++) {
    var t = list[i], coord = '';
    if (typeof t === 'string') {
      var m = re.exec(t);
      if (m) {
        var r = parseInt(m[2], 10);
        if (r >= 1 && r <= 15) coord = m[1].toLowerCase() + String(r);
      }
    } else if (Array.isArray(t) && t.length >= 2 && isFinite(+t[0]) && isFinite(+t[1])) {
      coord = coordName(+t[0], +t[1]);
    } else if (t && typeof t === 'object' && t.x != null && t.y != null) {
      coord = coordName(+t.x, +t.y);
    }
    if (!coord || seen[coord]) continue;
    seen[coord] = 1; out += coord;
  }
  return out;
}
function batchParseJson(text, fallbackName) {
  var data = null;
  try { data = JSON.parse(String(text || '').replace(/^\uFEFF/, '')); } catch (e) { return []; }
  var arr = [];
  if (Array.isArray(data)) arr = data;
  else if (data && Array.isArray(data.items)) arr = data.items;
  else if (data && Array.isArray(data.games)) arr = data.games;
  else if (data && Array.isArray(data.records)) arr = data.records;
  else if (data && Array.isArray(data.puzzles)) arr = data.puzzles;     else if (data && (data.code || data.position || data.moves)) arr = [data];
  var ruleNow = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  var out = [];
    if (Array.isArray(data) && data.length &&
      data.every(function (t) { return typeof t === 'string' || (Array.isArray(t) && t.length === 2); })) {
    var oneCode0 = batchJsonTokensToCode(data);
    var oneMv0 = [];
    try { oneMv0 = parseCode(oneCode0) || []; } catch (eOne) {}
    if (oneMv0.length >= 5) {
      return [{ name: batchLimitName(fallbackName), code: oneCode0, _mv: oneMv0, res: null,
        analyzed: false, rule: ruleNow, ruleDefined: false, created: Date.now(), date: batchDate() }];
    }
  }
  arr.forEach(function (o, i) {
    if (typeof o === 'string') o = { code: o };
    if (!o || typeof o !== 'object') return;
    var code = String(o.code || o.position || '');
        if (!code && Array.isArray(o)) code = batchJsonTokensToCode(o);
    if (!code && Array.isArray(o.moves)) code = batchJsonTokensToCode(o.moves);
    if (!code && typeof o.stones === 'string') code = batchStonesToCode(o.stones);
    if (!code) return;
    code = batchSanitizeCode(code, false);
    var mv = [];
    try { mv = parseCode(code) || []; } catch (eP) {}
    if (mv.length < 5) return;
    var rr = batchRuleVal(o.rule);
    var res = (o.res && typeof o.res === 'object') ? o.res : null;
    var hasAnalysis = !!o.analyzed || !!res;
    if (!hasAnalysis || rr == null) rr = ruleNow;
    out.push({ name: batchLimitName(o.name || (arr.length > 1 ? fallbackName + '（' + (i + 1) + '）' : fallbackName)),
      code: code, _mv: mv, res: res, analyzed: hasAnalysis, rule: rr,
      ruleDefined: hasAnalysis && batchRuleVal(o.rule) != null,
      _file: fallbackName, created: Date.now(), date: batchDate() });
  });
  return out;
}
