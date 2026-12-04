/* Meter Gomoku Trainer - analysis and calculation bridge. Wraps the native rapfi engine through in-process hard links and exposes evaluation/analysis APIs to the overlay UI. */
// Sections: i18n -> state -> rendering -> rules -> engine bridge (LocalAI) -> analysis
//           -> live analysis -> recognition (?vis=1) -> review (?rv=1) -> link (?link=1).

'use strict';

window.__gbTop = true;

var N = 15;

var RV_MODE = /(?:^|[?&])rv=1(?:&|$)/.test(window.location.search || '');

// ?rva=1 - Review and analyze (standalone review-analysis edition: no history / no recite review, per-move independent engine analysis)
var RVA_MODE = /(?:^|[?&])rva=1(?:&|$)/.test(window.location.search || '');

var VIS_MODE = /(?:^|[?&])vis=1(?:&|$)/.test(window.location.search || '');

var LINK_MODE = /(?:^|[?&])link=1(?:&|$)/.test(window.location.search || '');

// ?set=1 - the preferences window: its own WebView, narrow fixed-ratio panel (host: OpenSetWindow).
var SET_MODE = /(?:^|[?&])set=1(?:&|$)/.test(window.location.search || '');

// ?rvc=1 - Review 'detached window': chart + analysis log + three control segments only (host: standalone Win32/WebView2 window)
var RVC_MODE = /(?:^|[?&])rvc=1(?:&|$)/.test(window.location.search || '');

var HOST = !!(window.chrome && window.chrome.webview && window.chrome.webview.postMessage);

var tellHostDefer = false;
function tellHost(o) {
  if (!HOST) return;
  if (tellHostDefer) { setTimeout(function () { window.chrome.webview.postMessage(o); }, 0); return; }
  window.chrome.webview.postMessage(o);
}

var TEST_RV_RECORD = {
  ts: 0, src: 'local', hist: true,
  moves: [[7, 7, 1], [8, 7, 2], [7, 8, 1], [8, 8, 2], [7, 9, 1],
          [8, 9, 2], [7, 10, 1], [8, 10, 2], [7, 11, 1]],
};

// ---- i18n dictionary (zh / en) ----
var I18N = {
  zh: {
    title: 'Meter Gomoku',
    setup: '对局设置', mode: '模式', side: 'AI 执子', turn: '思考时间',

    secGame: '对局', secEngine: '引擎', secView: '显示选项', secCode: '局面',
    secFoldTip: '点击折叠 / 展开这个板块',

    rule: '规则', cores: '线程数', hash: '哈希表',
    weights: '引擎权重', weightsHint: 'NNUE 评估更准；传统估值更快，快棋更划算',
    wNnue: 'NNUE（准确）', wClassic: '传统估值（快）',
    variant: '引擎变体', vAuto: '自动（推荐）',
    vHintAuto: '自动：按本机指令集 + 实测吞吐选最快（推荐）',
    vHintBench: '本机实测最快：{v}',
    vHint512vnni: 'AVX-512 VNNI：宽向量 + int8 点积，现代 CPU 通常最快',
    vHint512: 'AVX-512：无 int8-VNNI 路径；Zen4 上与 VNNI 相当',
    vHintVnni: 'AVX-VNNI：256 位 int8 点积（部分 Intel CPU）',
    vHint2: 'AVX2：无 512 位路径，本系列权重下明显偏慢（约 1/3 速度）',
    vHintSse: 'SSE：最老兜底，仅应急',
    sysBench: '实测最快',
    candRange: '选点范围', maxDepth: '最大深度', maxNodes: '最大节点',
    cr2: '0 · 最窄（5×5）', cr2l3: '1 · 偏窄（5×5+3线）', cr3: '2 · 中性（7×7）',
    cr3l4: '3 · 推荐（7×7+4线）', cr4: '4 · 偏宽（9×9）', crFull: '5 · 最宽（全盘）',
    candRangeHint: '越大越不容易漏点，同时间算得更浅',
    multiPv: '分析点数', multiPvHint: '「分析计算」最多给出的点数（与分析面板同一设置）',
    multiPvUnit: ' 个点',
    mdNone: '不限', mnNone: '不限',
    phNone: '不限',
    phDepth: '4 ~ 128 的整数，留空 = 不限',
    phNodes: '0.1 ~ 4096（单位 M），留空 = 不限',
    coresHint: '本机 {n} 线程 · 上限 {m}',
    heatBest: '最佳', heatGood: '良好', heatFair: '一般', heatPoor: '劣势',

    sideAiB: 'AI 执黑', sideAiW: 'AI 执白',

    noNativeEngine: '本机不支持原生 AI 引擎（需要支持 AVX2 指令集的 CPU），AI 功能不可用',
    sideHintB: 'AI 执黑先走，你执白',
    sideHintW: 'AI 执白后走，你执黑（你开第一手）',
    sideHintBoth: 'AI 自打：黑白双方都由 AI 走，你只旁观 —— 棋盘正中那颗键就是开关键（❚❚ 停手 / ▶ 继续）',
    sideHintBothPlace: 'AI 自打已就绪，但「自由摆盘」是摆盘用的、不会自动走子 —— 切到「对弈」就自动下起来',
    spPause: '停手（暂停自动对弈）',
    spResume: '继续自动对弈',
    sideHintNone: '两个都不开：没有 AI，黑白双方都由你自己下',
    turnAiBoth: 'AI 自打 · 轮到{c}',
    turnYouBoth: '轮到你 · {c}（双方都你下）',
    showNum: '棋子序号', showNumHint: '棋子上标出第几手',
    showLog: '引擎日志', showLogHint: '显示引擎思考 / 分析日志',
    showCode: '局面代码', showCodeHint: '显示局面代码输入框',
    showCoord: '棋盘坐标', showCoordHint: '棋盘四周的字母 / 数字坐标',
    undoMark: '撤销步标记', undoMarkHint: '撤销 / 前进后，用细圆环标出刚消失 / 恢复的那一手位置',
    anaDataOn: '已显示分析数据',
    anaDataOff: '已隐藏分析数据',
    spCards: '窗口功能卡片展示',
    dynTime: '动态时间', dynTimeHint: '自动分配每手思考时间：总时限充裕时用满设定，接近用光才提前收手，不会算超时',
    bgThink: '后台思考', bgThinkHint: '轮到你思考时，引擎在后台继续深算这一局面，你一落子就能更快给出应对',
    bgThinkOffAi: 'AI 对打期间已自动关闭', bgThinkOffBusy: '有计算在跑，已自动暂停',

    rvNum: '序号', rvNumHint: '在棋子上标出它是第几手',
    rvKeyHint: 'Ctrl+Z 上一手 · Ctrl+R 重来（回到开局）',
    preview: '预览框', previewHint: '鼠标悬停时显示的圆角方框',
    fwd: '前瞻',
    fwdIdle: '点「前瞻」，从当前残局自动推演到五子连珠',
    fwdRunning: '推演中… 已推 {k} 手',

    fwdEta: '计算中 · 首手预计 {d} 秒内给出（加强全局计算），全程预计 {a} 秒 ~ {b} 秒',
    anEta: '计算中… 预计 {s} 秒内给出',
    fwdDone: '已模拟推演到五子连珠（共 {n} 手）——引擎模拟线，非算杀必胜：悬浮代码预览、点击确定到那个局势',
    fwdCap: '推演停在 {n} 手：引擎这一步没给出可下的点（引擎模拟线，非算杀必胜；局面变了会自动重推）',
    fwdFull: '棋盘已铺满（共 {n} 手）仍未连五 —— 和棋（引擎模拟线，非算杀必胜）',
    fwdVcf: 'VCF 算杀成功：{n} 手连续冲四必胜（防守每手都被迫）——悬浮代码预览、点击确定',
    fwdVct: 'VCT 算杀成功：{n} 手连续威胁（冲四/活三）必胜——悬浮代码预览、点击确定',

    fwdVcfHit: '找到VCF杀，共{n}手；进攻方：{c}（序号：奇数=进攻方落子，偶数=防守方落子）',
    fwdVctHit: '找到VCT杀，共{n}手；进攻方：{c}（序号：奇数=进攻方落子，偶数=防守方落子）',
    fwdVcfNone: '当前局面，{c}（所选进攻方）不存在VCF强制连续冲四杀棋',
    fwdVctNone: '当前局面，{c}（所选进攻方）不存在VCT强制连续冲四杀棋',
    fwdClear: '清除计算',

    markCleared: '已清除棋盘上的所有分析标记（分析计算 / 平衡点 / 扫描分析 / 前瞻 · VCF · VCT）',
    vcxPopTitle: '算杀结果',
    fwdAtkAuto: '进攻方：自动 —— 轮走方（算杀题面按惯例 = 子多的一方）。黑/白框只是**指示框，不可点**',
    fwdAtkB: '进攻方：黑棋（自动判定）',
    fwdAtkW: '进攻方：白棋（自动判定）',

    fwdFindVcf: 'VCF', fwdFindVct: 'VCT',
    fwdFindRun: '正在查找{k}……（多线程并行 + 迭代加深）',

    fwdProbing: '正在分析突破口：{r} ……（首次分析可能稍慢，随后逐手向前走；能接手就切进杀棋序列）',
    fwdVcxLater: '前瞻推进 {k} 手后，进攻方出现 {r} 杀（{n} 手）——已并入推演线，一路走到五连',
    fwdFiveNoVcx: '已五子连珠（共 {n} 手）—— 全程未出现{c}的 VCF / VCT 进攻可能，也未用到算杀（引擎推演线）',
    fwdBlack: '黑子', fwdWhite: '白子',
    fwdOk: '确定',
    fwdLegend: '进攻方指示框（不可点）：紫框 = 黑子，浅蓝框 = 白子；自动 = 轮走方（算杀题面 = 子多一方）',
    ten: '十打（叫 10 个候选点）',
    docTitle: 'Meter Gomoku',
    dragCard: '按住标题栏可拖动换位；点击小横杠折叠 / 展开卡片',
    codeTip: '局面代码：小写列字母 + 行号，逐手拼接（与 gomocalc.com 同格式）',
    nMoves: '{n} 手',
    about: '关于', aboutClose: '关闭',
    aboutTip: '版本、使用方法、功能与开源许可',
    aboutGuide: '使用方法',
    aboutGuideList: [
      { t: '一、开始一盘棋', ps: [
        '顶部「对局设置」里选模式：对弈（AI 自动应答）/ 摆盘（自由摆子，AI 完全不参与）/ 残局（自己摆一个局面来研究）。',
        '「思考时间」= AI 每手思考多少秒（内部按毫秒交给引擎）；时间越长棋力越强，热力的色档也随它变化。',
        '「AI 执子」是两个独立开关：只开「AI 执黑」→ 你执白；只开「AI 执白」→ 你执黑并开第一手；两个都开 → AI 与 AI 自打；两个都关 → 没有 AI，黑白双方都由你自己下。',
        '棋盘上直接点击落子。中间那颗 ▶ / ❚❚ 键：空闲时点它 = 让 AI 立刻替当前行棋方算一手并落下；AI 正在思考时点它 = 暂停。',
        '「重新开始」清空当前棋盘；「保存局面」把当前盘面写入本地历史文件备份（历史面板入口已隐藏，逐手回看请用「上一步 / 下一步」）。',
      ]},
      { t: '二、残局模式（自己摆一个局面来研究）', ps: [
        '棋盘下方三个键：「确定」/「顺序摆盘」/「任意摆盘」。顺序摆盘 = 黑白轮流落子；任意摆盘 = 点开右边的圆角小框，选「黑子」或「白子」后可连续摆这一色，数量与顺序都不限（比如 30 个黑子 + 10 个白子）。',
        '选中「黑子」键变浅紫、「白子」键变浅白蓝，一眼看得出正在摆哪一色。',
        '摆好后点最左边的「确定」→ 残局定下来，键变浅绿并显示「已确定」；此后「重新开始」会回到这个局面。再点一次「已确定」即解除，可重新摆。',
        '残局模式下 AI 全程不参与（辅助一手与热力都停摆），交换手类规则自动变灰 —— 摆盘研究不需要换先。',
      ]},
      { t: '三、计算评估', ps: [
        '「计算」= 单路深搜当前局面并把最佳点标在棋盘上（再点一次 = 停止计算）；「多点分析」按「分析点数」一次给出 2~8 个候选，圆圈里是名次与评估分。',
        '「平衡点」= 官方平衡搜索（引擎原生 **YXBALANCETWO 成对**，**不是**对弈引擎的搜索）按你选的「点数」给出黑白双方都没有明显优势的候选点，并把引擎给的评估分一并报出来；棋盘上的平衡点是一个细实线圆环，黑方淡紫、白方天蓝半透明填充，环里写胜率 / 评分 / 序号（|评估| ≤ 50 才是官方平衡窗口内的「平」；评估刻度 ScalingFactor=200 ⇒ 胜率 = sigmoid(评估/200)）；「点数」可在 1~6 之间切换（空盘固定 3 个：黑 1 固定天元，白 2 / 黑 3 由一次**成对**平衡搜索联合给出 —— 成对搜索才是官方口径的「平」，单点搜索在近乎空盘上评估会到 −350~−470，那是「一眼看出谁占优」的根源）；点数为奇数时**收尾那手也走成对搜索、只取这一对的第 1 手**，所以报出的评估分同样在 0 附近；「扫描分析」= 引擎原生 **YXSEARCHDEFEND**（Rapfi 整合包同一算法，宿主**不再补 PASS**）：候选范围临时放全盘，对每一个空点持续深算 —— 每个点的 % 就是「**轮到的一方**落在这里」的胜率（轮到黑是黑子的胜率，轮到白是白子的胜率）；圆环大小**固定**，只按「相对本帧最高胜率」分四档上色：最高一段是原本的蓝，之后依次海蓝、浅天蓝、白蓝，透明度随档位下降，最低一档也只减 25%（仍保留 75%）；搜索越算越深、越算越准，点「停止分析」后**最后一帧保留在棋盘上**，落子或「清除计算」才消失。',
        '「AI 视图」= AI 思考期间在棋盘上铺它的候选点（圆形、格内是评估分），AI 一落子就撤掉。',
        '「分析计算」= 棋盘下方的开关型功能键：开启后在**主车道**持续深算当前局面，铺出引擎当前榜单（最佳点+候选，最多 8 个）；随搜索加深自然微变并收敛，用户落子 / 悔棋自动重开会话，仪表盘用时跨轮累加；再点一次 = 停止。摆盘 / 残局 / 双人手动对弈同样可用。',
        '「清除计算」与「计算」并排：一键擦掉**本卡里任意项目**留在棋盘上的标记 —— 计算 / 多点分析 / 平衡点的徽标与评估分、扫描分析的固定圆环与百分比，以及前瞻 · VCF · VCT 的序号、虚线与代码链；只清标记，不动局面本身。',
        '「分析路线」= 「计算评估」卡片下方的高框：分析点数设成几就铺几条路线，每条是引擎回吐的整条 PV（名次 / 深度 / 胜率 / 评分 + 坐标链）；鼠标悬停某个坐标 = 预览这条线走到那一手，点一下 = 把这条线钉在棋盘上（搜索刷新也不会丢），再点一次取消；双击某个坐标 = 直接把这条路线走到那一手（gomocalc 的双击落线）。',
        '仪表盘同步给出深度、速度、节点、用时与评估分；下方评估曲线按黑 / 白两条记录整局走势（纵轴随分数自动进位）。',
      ]},
      { t: '四、前瞻 / VCF / VCT', ps: [
        '「前瞻」从当前局面逐手推演，一路走到盘面真的五子连珠才结束 —— 不凭引擎的胜负判断提前定性（最坏情况是铺满棋盘判和）。第一手会加强全局计算来找突破口，提示栏同时给出预计耗时区间。',
        '「VCF」= 连续冲四必胜搜索；「VCT」= 冲四 + 活三连续威胁搜索。两者都跑本地算杀器（多线程并行 + 迭代加深），命中即给出必胜线；没命中会明确告知「所选进攻方不存在该强制杀」。选了 VCF / VCT 时边走边回探，一能接手就切进杀棋序列。',
        '点「黑子 / 白子」框 = 指定算杀的进攻方（进攻训练选己方色，防守预判选对手色），再点一下取消。',
        '推演子是半透明的：数字 = 第几手；悬浮代码链可预览到那一手，点击代码选中、「确定」把这一段落到棋盘（之后还能接着往下确定）。',
        '推演每一步都做必应校验：能连五就连五、对手只差一手成五就必堵、对手活三而自己无四则必应 —— 防守方不会白白送掉杀棋。',
      ]},
      { t: '五、复盘', ps: [
        '顶栏「复盘」= 直接启动配套的「复盘分析」软件（Review and analyze，独立窗口、独立 Rapfi 引擎进程），分析当前局面不会影响训练器。',
        '「历史」入口已从顶栏移除，界面保持简洁；需要在训练器里逐手回看时，用棋盘下方的「上一步 / 下一步」和「重来」即可。',
      ]},
      { t: '六、识图（Gomoku Vision）', ps: [
        '「上传图片 / 截图」→ 选框自动贴住棋盘（并向外多留约棋盘 1/30 的余量，边缘棋子完整进图）→「识别」；结果同步成局面代码，可复制、也可载入练习。',
        '「修改」= 人工微调：交换黑白子（点一黑一白即互换）、删除棋子、补充黑子 / 白子；Ctrl+Z 撤销。',
        '「VC 模式」= 算杀题模式：黑白子数可以不等，补充黑 / 白子不限数量、删除棋子任意删，左侧提示栏逐条说明。载入练习后自动切成残局模式，只预设进攻方（子多的一方），算杀不会自动开 —— 点「VCF」或「VCT」由你自己决定。',
        '「裁剪」可在识别前先框选图片区域；每次上传的图片自动进「图片抽屉」（超过 150 张清最老），支持多选、删除与复制。',
      ]},
      { t: '七、规则与外观', ps: [
        '规则：无禁手 / 无禁手 · 长连不赢 / 连珠（有禁手，黑方三三、四四、长连禁手）；前瞻与算杀都跟随所选规则。',
        '界面语言只在「设置」窗里切换（中文 / English），切换后训练器与复盘分析等所有窗口同步；「主题」打开主题窗（20 套主题 + 自定义调色板）；右栏卡片可拖动换位、点小横杠折叠，布局自动记忆。',
      ]},
      { t: '八、连线功能（对战平台 / 外部棋局）', ps: [
        '打开与框选：顶部「连线」键打开连线窗 → 点「框选棋盘」在屏幕上拖出目标棋盘的范围 → 点窗栏的「识别」键。框由紫色变蓝绿色、四角出现 L 形角框与定位点 = 识别成功。识别全程静默在后台做（帧间像素差分：画面静止时零消耗，棋子一变才重新识别），框色不会来回闪。',
        '分工：连线窗负责识别与 AI；主窗大棋盘只同步显示识别到的局面与执子设置，不参与评估、不落子 —— 所以不会出现两侧互相抢着算的情况。',
        'AI 执子与思考时间：连线窗的「AI 执黑」/「AI 执白」二者互斥，选中会无条件同步到主窗「对局设置」里的执子；「思考时间」同样同步（两边一个口径）。',
        '自动落子：打开后识别到对方落子即自动思考，并用三级模拟点击替你落子（先 PostMessage 直达目标窗口，无效升 SendInput，再不行用真实点击兜底），物理鼠标全程不受干扰；一局结束（五子连珠）自动关闭，下一局需重新打开。',
        '平衡点：点它的同时会自动取消已选的 AI 执黑 / 执白（避免相互干扰）。旁边的「点数（N）」按键在 1~3 之间循环，决定这次要标出几个平衡点。空盘时走**官方定式**：先让引擎按当前规则吐官方开局（禁手用禁手公式、无禁手用无禁手公式，**绝不混用**），引擎不可用时退到本地公式表（无禁手 = 官方 Swap2 三手 9 组，禁手 = RIF 26 组，两张表都经引擎实测只留平衡定式、必胜定式一条都不加）；再不行才在中心区逐手取点。所以开局这三手是「官方平衡开局」，不是对弈引擎算出来的最强手（点数小于 3 时只取前几个点）。棋盘上已有棋子时，走原生 YXBALANCETWO 成对搜索逐个给出：1 点 = 一对只取第 1 手，2 点 = 一对，3 点 = 两对取前三点，并报出评估分（|评估| ≤ 50 才算平）。任何手数都能用，不再限于开局。黑紫白天蓝，可反复点击重新评估。评估完成引擎随即释放；主棋盘上标记只在下对颜色时消失 —— 没落对的标记保留；连线窗则不同：标记不按颜色逐个消失，而是从生成标记那手起，又下了「点数」个新子时整层标记同时消失（连线窗里标记始终盖在识别画面最上层，但不会被截图识别）。撤回会自动恢复，主棋盘上撤到生成标记之前则整层消失；也可点「取消」清除标记。',
        '平衡点 + 自动落子的顺序逻辑：先点平衡点、后打开自动落子 → 计算完成时若自动落子已开，就按顺序自动把这几个平衡点落下（与单机版五子棋助手完全一致）；若是计算完才打开自动落子，则打开的那一刻按序补摆。自动落子在任何手数下都会配合生效。',
        '交换评估：与平衡点相互独立的另一项功能，用于评估当前交换局面的优劣，判断是否值得交换。',
        '盘中标记：推荐落点为天蓝圈；平衡标记为圆形 —— 上半中空显示落子序号、下半半透明填充显示评估分，黑子紫、白子天蓝；全部直接画在识别框内的对应交点，位于截图识别不到的最上层（绝不会被误读成棋子）。',
        '关闭：关掉连线窗后，主窗自动恢复你自己原来的模式与设置，对弈 / 计算等功能照常使用。',
      ]},
    ],
    updLine: '最新版下载：', updPwd: '密码',
    checkUpdate: '获取最新版',
    updateOpened: '已打开下载页，密码 {p} 已复制',
    aboutVer: '版本', aboutFeat: '功能', aboutOss: '开源组件', aboutLic: '许可',
    aboutUpdates: '最近更新',
    aboutUpdateList: [
      { v: '4.52', items: [
        '复盘版：计算评估的「分析路线」加高为完整内板块，去掉嵌套滚动条并隐藏前瞻；黑白柱状图按一黑一白合并成一根柱，标号为手数',
        '图表悬停信息移到上方提示框；曲线常态标签加大并避让曲线，选中棋子加发光虚线框',
        '「其他设置」改为天蓝色文字；左侧控制栏宽度调整为原来的 0.9；界面品牌统一为 Meter',
        '完整支持中英文切换（设置窗或复盘控制栏的中 / EN 键）；适配低分辨率屏幕与 Windows 10 以上系统',
      ]},
      { v: '4.51', items: [
        '「全盘分析」改名「扫描分析」，候选范围不再强行铺满全盘，回到参考包 Rapfi-YixinBoard 的做法：只扫选点范围覆盖到的那一片（形状跟着棋子走，不是固定几何形状）',
        '平衡点环改成细实线，环内填半透明紫（黑）/ 天蓝（白），里面的胜率、评分与序号清晰可见',
        '「分析路线」框高一倍，滚动条去掉上下箭头统一成细标准样式，也不再显示「悬停预览」的提示文字',
        '移除「指导视图」；「关于」里的「主页」按钮移到标题行',
      ]},
        { v: '4.50', items: [
        '「扫描防守」改名「扫描分析」，算法回到参考包 Rapfi-YixinBoard 的原样：不再补 PASS，候选范围放到全盘，每个点是「轮到的一方落在这里」的胜率（轮到黑是黑子，轮到白是白子）',
        '扫描分析的圆环大小固定，只按「相对本帧最高胜率」分四档上色：蓝 → 海蓝 → 浅天蓝 → 白蓝，透明度随档位下降、最低一档只减 25%',
        '平衡点只保留 1 点 / 2 点两档；圆环改成自研网页版的版式：上半是胜率、下半是评分，序号做成左上角的小徽标，环是虚线',
        '「计算评估」下面新增「分析路线」框：分析点数有几条候选就铺几条路线，每条上面一行是这局的「题目」（名次 / 深度 / 胜率 / 分数），下面是与引擎日志同款的代码框；坐标悬停 = 预览到这一手，点一下 = 把这条线钉在棋盘上',
      ]},
      { v: '4.48', items: [
        '棋子新增「玉石」材质（层状浅杂色 + 玻璃光泽），仿真棋子也有落盘微阴影；棋盘改为 2 倍超采样，棋子、序号、网格线全部变清',
        '「对局」新增「动态时间」开关：简单局面少算、难局多算（最多 +15%），见杀局面只用 40%，省下的时间存进时间池供后续调用；关闭后严格按设定秒数思考',
        '修复必胜 / 必败局面偶尔长时间无响应、进度一直停在深度 0 的问题（mate 后空迭代 24 次、START_DEPTH 跳层两条原因）',
        '设置窗选项标题改为天蓝色（背景为天蓝时自动转为黑 / 白）；顶部三个卡片开关新增「窗口功能卡片展示」框',
        '「字体 → 棋子」一行在「适中 / 较大」字号下不再挤出，按钮组刚好填满整行；棋子序号三档字号整体收小',
      ]},
      { v: '4.47', items: [
        '设置窗成为独立主控窗：常驻置顶、固定比例（宽:高 = 1:1.618）随屏幕自适应、启动预热点开即现、最小化直接进任务栏并拥有独立任务栏入口；加载画面只显示 Gomoku Settings',
        '主窗与设置窗双向实时联动：在设置窗里改 AI 执子会立即让引擎行棋，线程 / 哈希 / 选点范围 / 分析点数 / 主题 / 语言全部即时同步到所有窗口；打开连线窗不再收纳主窗卡片、也不再写独立的连线存档 —— 连线里的 AI 参数初始一律听从主窗当前设置',
        '棋盘下方「设置」键移除，顶栏「设置」为唯一入口；「恢复默认」配色键不再换行',
        '棋盘标线 / 坐标按设备像素对齐（近黑深灰高清），局面代码框并入引擎仪表盘日志下方，棋子默认显示手数序号（思源宋体）',
        '「分析计算」统一为一个开关（棋盘下方与计算评估卡同一状态），平衡点改为一次不间断的持续搜索并实时标记成对落点，再次点击自动落子',
      ]},
      { v: '4.46', items: [
        '识别参数真正生效：5 项阈值（灰度 / 黑白偏移、黑 / 白百分比）任意一项偏离默认值就切换到严格判定 —— 结果按你设的参数出，底层的「松阈值重判 / 自制读子 / 局部对比」整条兜底链不再静默改写；只有全部保持默认时才启用兜底',
        '后台思考重做：改用引擎原生 pondering（与官方整合包同一套节奏）—— 开着时对手思考期间引擎就在算我方应对，你一落子它已就绪；关着时引擎落子后立刻停，不再空转（CPU 常年高占用的一大来源）',
        '对局设置新增「style（谨慎度）」六档：0 最激进（5×5 候选）… 5 最谨慎（全盘），默认 3（官方推荐档），带方向说明；同一板块新增「多主变」行（1~8，默认 3）',
        '「分析点数」与「多主变」共用同一份值、两端双向同步，并接通多点分析、前瞻深算（下限放到 1~2）与扫描分析的候选上限',
        '引擎变体自动基准修正：auto-bench 之前会把 avx2 误判成最快，现在按实测 nps 选出真实最快的变体',
        '候选点去重下沉到引擎回执层：同一个点只出现一次，不再出现重复名次',
        '对局设置卡片分组：只有「引擎」板块（选点范围 / 分析点数 / 线程 / 哈希）用虚线框，其余板块不加框',
        '英文界面补齐全部占位符（{n} / {p} 等不再原样露出）；修复日志并发写偶发丢行',
      ]},
      { v: '4.43', items: [
        '识图图片适应性大升级：深色 / 浅色主题、旋转截图、拍屏照片、低对比与模糊图都能读 —— 新增「局部对比读子」第三套判别器、找盘阶梯（3×3 高斯 → CLAHE 均衡 → 1.5× 放大），以及网格对不上时的几何校验兜底',
        '识图「识别参数」面板：打开即自动收起棋盘代码框，提示行改成固定高度的虚线文本框 —— 拖滑动条时整列不再上下抖',
        '界面资源合并为单一 ui.pak（不再是一堆 .enc 文件）：避免被杀毒软件当成「加密文档」误删导致窗口白屏；真缺文件时会显示一张诊断页（告诉你加白名单后重装），而不是一片空白',
      ]},
    ],
    aboutApp: 'Meter Gomoku',
    aboutFeatList: [
      '三种模式：对弈（AI 执黑 / AI 执白可自由开关，两个都开即 AI 自打）/ 自由摆盘 / 残局（自摆局面 + 「确定」定盘，重新开始回到该局面）',
      '前瞻推演：一路走到盘面真的五子连珠；VCF / VCT 本地算杀（多线程并行 + 迭代加深）',
      '计算评估：计算 / 清除计算 / 多点分析 / 平衡点（1 或 2 点）/ 扫描分析，另配 AI 视图与面板下方的「分析路线」框',
      '评估曲线：纵轴随分数动态进位，最大可到 ±1200；仪表盘给出深度 / 速度 / 节点 / 用时',
      '三种规则：无禁手 / 无禁手 · 长连不赢 / 连珠（有禁手）',
      '识图：截图或上传自动贴盘识别，VC 算杀题模式，人工修改（换色 / 删子 / 补子 / 裁剪）与图片抽屉',
      '复盘分析：棋盘下方「生成分析报告」一键生成 Word 报告（1000×1000 棋盘渲染图、局面代码、逐手胜率 / 分数表）；顶栏「复盘」直接启动独立的复盘分析软件',
    ],
    aboutKeys: '快捷键',
    aboutKeysList: [
      ['Ctrl + C', '复制当前局面代码'],
      ['Ctrl + V', '粘贴局面代码（校验后落盘）'],
      ['N', '清空棋盘，开新局'],
      ['A / ←', '后退 1 手'],
      ['D / →', '前进 1 手'],
      ['W / ↑', '前进 5 手'],
      ['S / ↓', '后退 5 手'],
      ['Q', '棋盘逆时针旋转 90°'],
      ['E', '棋盘顺时针旋转 90°'],
      ['Z', '棋子序号显示开关'],
      ['X', '棋盘坐标显示开关'],
      ['C', '分析数据显示开关'],
      ['Space', '开始 / 继续 / 暂停分析'],
    ],
    aboutOssList: [
      ['Rapfi', '五子棋 / 连珠引擎内核（原生引擎 rapfi-native，随本软件分发）', 'GPL-3.0'],
      ['OpenCV', '棋盘与棋子识别（静态链入 GomokuVision.exe，不额外分发 DLL）', 'Apache-2.0'],
      ['Microsoft WebView2 Runtime', '桌面界面运行时（由 Windows / Edge 提供，本软件不分发）', '专有'],
    ],
    aboutOssNote: '说明：上表只列随本软件分发、或运行时必需的第三方组件。开发期用来对拍的脚本与其依赖（NumPy、Pillow 等）只在本机跑，不随本软件分发，因此不在此列。',
    aboutLicText: '本软件自身的界面与配套代码以 MIT 许可发布。棋力内核 Rapfi 以 GPL-3.0 发布，本软件以独立进程的方式调用它（本地管道，不监听任何端口），双方只通过消息与本地文件句柄通信，不与其合并为同一作品；随本软件分发 Rapfi 时，须一并保留它的许可证与源码获取方式（可从其上游仓库 dhbloo/rapfi 取得对应源码）。识别所用的 OpenCV 以 Apache-2.0 静态链入 GomokuVision.exe。界面运行时 Microsoft WebView2 由 Windows / Edge 提供，按其自身条款使用，不随本软件分发。以上各组件的著作权与许可均归各自作者所有。',
    engine: '引擎仪表盘', depth: '深度', speed: '速度', nodes: '节点', time: '用时',
    calcOn: '计算中', calcIdle: '空闲',

    tagAiMove: 'AI 落子', tagAssist: '辅助建议', tagHeat: '热力图', tagCoach: '教练',
tagDefend: '扫描分析', tagCalc: '计算评估', tagNbest: '多点分析',
    tagLiveAna: '分析计算', tagBg: '后台思考', liveAna: '分析计算', liveAnaStop: '停止分析',
    liveAnaBan: 'AI 自打：黑白双方都由 AI 走，没有用户执子方可分析，功能键停用',
    liveAnaRun: '分析计算 · 持续深算中 · 当前深度 {d}',
    anCalcRun: '计算评估 · 持续深算中 · 当前深度 {d}',
    anNbestRun: '多点分析 · 持续深算中 · 当前深度 {d}',
    liveAnaStopped: '已停止计算 · 深度 {d} · 保留停止时刻的标记与评估',
    btnAiside: 'AI 执子', btnSet: '设置', pinFix: '固定',
    numOn: '序号：开', numOff: '序号：关',
    codePasteBad: '粘贴失败：不是有效的局面代码，棋盘未改变',
    codePasted: '已粘贴局面代码：{n} 手',
    codeCopied: '已复制整盘局面代码：{n} 手',
    codeCopyEmpty: '棋盘上还没有棋子，无法复制局面代码',
    pinFixTtl: '固定这张卡片：设置里开其它卡片时它不再被收起',
    pinCloseTtl: '取消固定并关闭这张卡片',
    setWin: '设置', setLang: '语言', pinOff: '取消固定',
    cardOnTtl: '显示在主界面 · 点击隐藏',
    cardOffTtl: '已隐藏 · 点击显示在主界面',
    langTip: '点击切换到 English',
    setHint: '选中后，这张卡片显示在主界面（棋盘旁的那一列）。',
    setGrpUi: '界面', setGrpShow: '显示在主界面',
    setDescLang: '界面文字：中文 / English',
    setDescColor: '主题、棋子与背景配色',
    setDescFont: '字体大小、界面 / 日志 / 棋子数字字体',
    display: '显示', other: '其他', engineNav: '引擎',
    spAbout: '关于', spAboutTtl: '关于',
    raApp: 'Meter Gomoku · 复盘分析',
    raTag: '独立五子棋复盘分析工具 · Review and analyze',
    raGuideList: [
      { t: '一、摆好局面', ps: ['在棋盘上直接落子，或把局面代码粘贴到左侧代码框；标题行会实时统计黑 / 白手数。'] },
      { t: '二、开始分析', ps: ['设置「分析时长」（支持一位小数）和「起始手数」，点左侧或棋盘下方的「开始分析」。每一手落下后都会对整盘重新搜索，给出该手走子方的胜率 / 分数。'] },
      { t: '三、查看结果', ps: ['「黑白」柱状图每一手一根柱：柱子上方是本手走子方的胜率 / 分数，下方是手数，外框颜色对应黑（紫）/ 白（天蓝）；曲线展示整盘走势，悬停即可联动棋盘。'] },
      { t: '四、复盘操作', ps: ['棋盘下方提供上一步 / 下一步 / 新建一局，以及旋转、翻转、平移；这些变换都是同构的，不会让已有分析结果失效。'] }
    ],
    raFeatList: [
      '逐手整体评估：每个新子落下后都对整盘重新搜索，黑白胜率互补',
      '柱状图 / 曲线：单手续航、黑白分色、悬停联动棋盘',
      '分析对象：黑白 / 只黑 / 只白',
      '棋盘变换：旋转、翻转、平移，分析结果保持有效',
      '局面代码：复制 / 粘贴 / 一键载入',
      '界面语言：只能在设置窗切换，所有窗口同步更新'
    ],
    raUpdateList: [
      { v: '4.52', items: [
        '黑白柱状图改为每一手一根柱：上方显示走子方胜率 / 分数，下方只显示手数',
        '柱体外圈用黑（紫）/ 白（天蓝）细边线包裹，柱体按黑白胜率互补铺满',
        '「其他设置」移入标题行左侧，标题行中间显示黑 / 白手数',
        '分析时长支持一位小数',
        '棋盘下方新增上一步 / 下一步 / 从新开始与旋转 / 翻转 / 平移；左侧「重来」改为「从新开始」',
        '开始分析按钮改为天蓝色细边框；每个控制键占控制栏 1/2 宽，数字输入框加长'
      ]}
    ],
    font: '字体', fontTtl: '字体设置', fontSize: '字体大小',
    fontSmall: '较小', fontNormal: '合适', fontLarge: '较大', fontCur: '当前',
    fontTabUi: '系统', fontTabLog: '提示', fontTabNum: '棋子',
    fontOk: '确定', fontApplied: '已应用',
    fontPickHint: '点击上方字体预览，选定后按「确定」应用',
    fontNumS: '小', fontNumM: '中', fontNumL: '大',
    fontWeight: '粗细', fontWLight: '细', fontWNormal: '常规', fontWMedium: '中等',
    fontWBold: '加粗', fontWBlack: '特粗', fontItalic: '斜体',
    fontStoneReal: '仿真', fontStoneJade: '玉石', fontStoneFlat: '扁平',
    fontSampleUi: '对局设置 · 分析计算 · 评估 Meter Gomoku 0123456789',
    fontSampleLog: '引擎：Rapfi · 深度 24 · 节点 4.5M · 用时 1.92s',
    fontSampleNum: '1 2 3 4 5 6 7 8 9 10',
    fontDefault: '系统默认',
    setDescEngine: '深度、速度、节点、局面代码',
    setDescAnalysis: '分析计算、平衡点、扫描分析',
    setDescSetup: '模式、思考时间、规则、引擎参数',
    aiSideB: 'AI 执黑', aiSideW: 'AI 执白', aiTurnLbl: '思考时间',
    tagBal1: '一手平衡', tagBal2: '二手平衡', tagFwd: '前瞻推演', tagTen: '十打选点',
    eval: '评估', best: '最佳', curve: '评估曲线', blackCurve: '黑子', whiteCurve: '白子',
    score: '分数', winRate: '胜率',

    history: '历史', saved: '保存历史', openDrawer: '历史',
    saveSel: '保存选中', delSel: '删除', openSel: '打开', closeDr: '关闭',
    selAll: '全部选中', selNone: '取消全选',
    drTip: '勾选若干局，点「保存选中」→ 永久存入「保存历史」',

    drExp: '导出', drImp: '导入',
    ctxOpen: '打开复盘', ctxRename: '重命名', ctxExport: '导出这一局',
    ctxToSaved: '存入「保存历史」', ctxDel: '删除',
    namePh: '给这局起个名字',
    expNone: '没有可导出的历史',
    expOne: '已导出 1 局为 txt（在「另存为」里选路径）',
    expDone: '已导出 {n} 局为 txt（在「另存为」里选路径）',
    impDone: '已导入 {n} 局到历史',
    impNone: '这段文本里没有能识别的局面代码（每行形如 h8h9g7…）',
    impFail: '读取 txt 失败',
    renamed: '已重命名',
    code: '局面代码', copy: '复制', paste: '粘贴', load: '载入',
    pasteLoad: '粘贴并载入（回车也可载入）',
    copied: '局面代码已复制', codeLoaded: '局面代码已载入棋盘', clipEmpty: '剪贴板里没有文本',
    codeBad: '局面代码读不出来：形如 h8h9g7（小写列字母 + 行号，逐手拼接）',
    reset: '重新开始', redo: '重来',
    play: '播放', pause: '暂停',
    recite: '背诵复盘', replay: '回顾复盘', exit: '退出复盘',
    review: '复盘', prev: '上一步', next: '下一步', savePos: '保存局面',
    rotTtl: '整体棋子顺时针旋转 90°（坐标轴不动）', mirrorTtl: '翻转棋子布局',
    shiftTtl: '局面平移', shiftBtnTtl: '局面步进（整体平移一格）',
    mvFv: '左右', mvFh: '上下', mvD1: '╲', mvD2: '╱',
    mvFvT: '左右翻转', mvFhT: '上下翻转',
    mvD1T: '对角翻转（左上↔右下）', mvD2T: '对角翻转（右上↔左下）',
    mvUpT: '整体向上平移一格', mvDownT: '整体向下平移一格',
    mvLeftT: '整体向左平移一格', mvRightT: '整体向右平移一格', closeTtl: '关闭',
    layoutRV: '复盘模式下不能调整布局', layoutBusy: 'AI 思考中，请稍候再调整布局',
    shiftOOB: '有棋子会被移出棋盘，无法向该方向平移',
    posSaved: '局面已保存为 PNG 图片', posSaveFail: '局面保存失败',
    pause: '暂停', resume: '继续', assistHint: '点击：AI 辅助计算一次并落子一着',
    reciteHint: '背诵复盘：凭记忆把下一手落在棋盘上，错了会用粉红圈标出。',
    miss: '背错', turnBlack: '轮到黑棋', turnWhite: '轮到白棋',

    turnYou: '轮到你', turnAi: '轮到 AI',
    over: '对局结束', thinking: 'AI 思考中…', paused: '已暂停', youWin: '你赢了', youLose: 'AI 获胜',
    analyzing: '分析模式：不自动落子，只看候选与热力',
    modePlace: '自由摆盘',

    modeEndgame: '残局',
    egSeq: '顺序摆盘', egFree: '任意摆盘', egB: '黑子', egW: '白子',
    egFreeOn: '任意摆 {c}',
    egHint: '残局模式：AI 不参与，你摆什么它就是什么。「顺序摆盘」= 黑白轮流落子；「任意摆盘」= 弹出圆角小框选黑子或白子，选中一色后可在棋盘上连续摆放（不限数量、不限顺序，比如 30 黑 + 10 白）。摆好的盘面就是首帧，可直接保存到历史或开始研究。',

    egOk: '确定', egOkOn: '已确定',
    egLockedHint: '残局已确定，已自动切到「摆盘」：「重新开始」会回到这个残局，存进历史时它就是首帧（历史里标 Endgame），背诵复盘也从残局开始。要重摆就回「残局」模式。',

    egDash: '残局：自己摆局面，AI 不参与',
    egDashLocked: '残局已确定 · 重新开始回到它',
    offline: 'AI 引擎还没就绪（首次启动要加载模型，几秒）。马上自动重试。',
    offlinePill: '引擎未连接 · 正在重试…',
    rvSpeedTtl: '单步间隔 0.5~5 秒',
    closeCard: '关闭卡片',
    rvFree: '复盘 · 自由摆盘，不连 AI',

    rvWindow: '复盘 · 纯棋盘',
    rvPure: '复盘 · 自己落子（没有 AI，也没有禁手/规则）',
    rvFromHist: '复盘 · 从历史打开的一局',

    rvNothing: '棋盘还是空的：先在棋盘上摆几手，或去历史里挑一局',
    srcLocal: '本机', srcDesktop: '桌面', srcBookmark: '书签',
    theme: '深色', theme2: '浅色', themeCustom: '自定义',

    color: '主题', cpClose: '关闭', cpReset: '恢复默认',
    cpTheme: '主题', cpTarget: '调色对象', cpBoard: '棋盘', cpPage: '背景',
    cpHex: 'RGB 代码', cpPreset: '预制色',
    cpCustom: '自定义', cpBackThemes: '返回主题',
    cpThLight: '浅色', cpThDark: '深色',
    cpThPaper: '宣纸', cpThCeladon: '青瓷', cpThMist: '雾蓝', cpThBluegray: '蓝灰',
    cpThDune: '沙丘', cpThTundra: '苔原', cpThDusk: '暮蓝', cpThWalnut: '炭棕',
    cpThPine: '深青', cpThWine: '酒褐', cpThInk: '夜墨', cpThMauve: '夜紫',
    cpThSlate: '石青', cpThNavy: '夜蓝', cpThSilver: '银灰', cpThGraphite: '石墨',
    cpThDawn: '晨霞', cpThAurora: '极光',
    cpThLatte: '奶咖', cpThBamboo: '竹青', cpThLotus: '藕荷', cpThLavender: '薰衣',
    cpThApricot: '杏色', cpThJade: '青玉', cpThClay: '陶土', cpThFog: '雾灰',
    cpThGlacier: '冰川', cpThWheat: '麦黄', cpThPlum: '梅子', cpThForest: '松林',
    cpThIndigo: '靛蓝', cpThCocoa: '可可', cpThRosewood: '花梨', cpThOcean: '深海',
    cpHintB: '调的是棋盘底色；网格线、星位、坐标轴会自动跟着深浅变化',
    cpHintP: '调的是页面底色；卡片与文字会自动按明暗跟随',
    cpBad: '色值读不出来：要 #rrggbb，或 rgb(r,g,b)',

    cards: '卡片', cardsHint: '选择显示的面板',
    cardSideL: '左', cardSideR: '右',

    analysis: '计算评估',

    anCalc: '分析计算', anStop: '停止计算', anDefend: '扫描分析', anStopScan: '停止分析',
    anNbest: '多点分析', anBal: '平衡点', anBaln: '点数', anBalBtn: '平衡点',
    anDefendDone: '扫 {c} 点：%越高越要防，W=距赢 L=距输',
    anDefendRefine: '持续加深…第 {r} 轮 · 每轮 {t}s',
    anDefendStable: '已收敛，结论稳定',
    anScanRun: '扫描分析 · 引擎扫描中… 深度 {d} · 已扫 {c} 点（% = 轮到的一方落在此处的胜率）',
    anScanFrozen: '已停止分析：保留最后一帧（{c} 点）——落子 / 清除计算后消失',
    rtTitle: '分析路线',
    rtLegend: '评分 = 引擎评估值（正 = 该行首手方占优）· 深度 = 已完成整轮（d 值）· 胜率 = 该行首手一方视角',
    rtEmpty: '点「多点分析 / 分析计算 / 平衡点」后，这里按点数列出每一条相关路线',
    rtWin: '胜率',
    rtScoreTip: '评分：引擎给的评估值（不是胜率；正 = 该行首手方占优，|评分| ≤ 50 为官方平衡窗口）',
    rtDepthTip: '深度：已完成整轮搜索的深度（d25 = 25 轮全部跑完）',
    rtWinTip: '胜率：按该行首手一方的视角换算（引擎 WINRATE，或由评分换算）',
    balPtBtn: '{n} 点',
    balPtHint: '平衡点数：点击循环 1 点 ⇄ 2 点（空盘固定 3 手）',

    shell: '搜索',

    sysCpu: '处理器', sysCore: '核心', sysIsa: '指令集', sysMem: '系统内存', sysUse: '占用',
    sysOs: '系统', sysDisk: '磁盘可用', sysAvail: '可用',
    sysNative: '原生引擎', sysWasm: '网页引擎', sysUnknown: '未知',

    hmExcl: '独占', hmExclVal: '整档 {m}MB 给当前事件（落子 / 分析二选一）',
    hmFloor: '待机', hmFloorVal: '其余车道各 64MB 保活',
    hmUse: '占用', hmSum: '合计', hmPct: '占内存',

    abSys: '系统信息', abSysNone: '尚未收到宿主系统信息',
    abSysCpu: '处理器', abSysIsa: '指令集', abSysMem: '系统内存',
    abSysCores: '{p} 核 {l} 线程', abSysCache: 'L1 {a} · L2 {b} · L3 {c}',
    abSysUsed: '已用 {u}% · 可用 {a}', abSysEngine: '引擎变体',
    fwdAiOff: '前瞻已接管引擎：AI 自动落子暂停（关前瞻恢复）',
    vis: '识图',
    visTitle: '识图 · 把棋盘图片变成局面',
    visTtl: '把棋盘图片变成局面',
    visHint: '支持一次选多张（至多 150 张）；白框里可直接 Ctrl+V 粘贴图片，截屏弹出三键选择',
    visBoxHint: '在这里输入或粘贴局面代码（如 h8h9g7…，回车即载入）\n也可以 Ctrl+V 直接粘贴棋盘图片',
    visBoxHintCode: '局面代码（改完回车重新解析；Ctrl+V 可粘贴图片）',
    visUpload: '上传图片', visShot: '屏幕截图',

    visCrop: '裁剪', visCropTitle: '裁剪图片', visCropHint: '拖动鼠标框选要保留的区域',
    visCropReset: '重置', visCropCancel: '取消', visCropOk: '确定',
    visCropNone: '当前没有图片可裁剪 —— 先「上传图片」或「屏幕截图」',
    visCropSmall: '框选区域太小，请拖一个大一点的矩形',
    visCropDone: '已裁剪（{w} × {h}）', visCropFail: '裁剪失败，图片可能已损坏',
    visRec: '重新识别', visLoad: '加载到练习',
    visRc: '识别参数', visRcGeneral: '通用', visRcCancel: '取消', visRcOk: '确定',
    visRcOn: '识别参数：拖动滑动条立即重新识别（实时预览）并自动保存；「通用」恢复默认，「取消」回到打开时那组值',
    visRcOff: '识别参数已收起（这 5 项阈值仍按当前值生效）',
    visRcGeneralMsg: '已恢复通用识别参数（引擎默认阈值）',
    visRcOkMsg: '识别参数已确定',
    visRcCancelMsg: '已取消本次调整，识别参数回到打开时的值',
    visShotBusy: '请选择截图方式（屏幕上弹窗）…',
    visShotFail: '截屏失败：屏幕上没有可截取的内容',
    visWorking: '识别中…',
    visBad: '暂时没识别出棋盘和棋子：图片可能太模糊、棋盘占图太小；换一张更清晰、棋盘更大的图片试试',
    visNoStones: '识别到了棋盘，但没有读出棋子：图片可能模糊，或棋子与棋盘对比度太低',
    visRetry: '视觉引擎没有回话，正在自动重试…',
    visTimeout: '视觉引擎超时没有回话（已自动重试一次）：请点「重新识别」，或换一张更清晰的图片',
    visLowRes: '图片分辨率较低（{w}×{h}），识别可能不准确',
    visOk: '识别到 {b} 颗黑子、{w} 颗白子',
    visSuspect: '当前图片可能模糊，识别不准确，请人工核对；',
    visPartial: '当前棋盘可能不完整（残盘），已按棋子排布居中加载；',
    visNone: '先上传图片或截屏，再来识别',
    visLoaded: '已发送到练习窗口接着下',
    visName: '识图局面',
    visSrc: '识图',

    visPillTip: '点这里打开图片抽屉（选一张 / 移除）',
    visDelTitle: '移除这张',
    visDrawerTtl: '图片',
    visDrawerClose: '收起抽屉',
    visVdTip: '点缩略图选中 · ✕ 移除 · 点空白上传',

    visSel: '选择', visSelAll: '全选', visDelSel: '删除',
    visSelOn: '多选：开', visSelOff: '选择',
    visSelTip: '点选 = 勾选 · Ctrl+点 = 多选 · Shift+点 = 范围选 · Ctrl+A = 全选',
    visCopied: '已复制图片到剪贴板',
    visCopyFail: '复制失败：这张不是图片',

    visOpenApp: '用系统看图软件打开',
    visOpenTip: '双击图片 = 用系统默认看图软件打开这一张',
    visNoSel: '先勾选图片（「选择」或 Ctrl+点缩略图）',
    visDelDone: '已删除 {n} 张图片',
    visEdit: '修改',
    veSwap: '交换黑白子', veDel: '删除棋子', veAdd: '添加黑白子',
    veAddB: '黑子开始', veAddW: '白子开始',
    veUndo: '撤销', veUndoNone: '没有可撤销的操作（每步落定后才能撤）',
    visCountBad: '★ 黑白数异常（黑 {b} / 白 {w}）—— 已禁用「保存到历史 / 加载到练习」，请用「修改」修正后再试',
    visVc: 'VC 模式', visVcTip: '算杀题模式：黑白子数不统一也可保存/加载（VCF/VCT 题面常见黑远多于白）；加载到练习后只预设进攻方，算杀由你点「VCF / VCT」自己开',
    visVcOn: 'VC 模式开：黑白子数不统一也可保存/加载；加载后请自己点「VCF」或「VCT」开始算杀（默认进攻方 = 子多一方）',
    visVcOff: 'VC 模式关：恢复黑白子数校验（黑=白 或 黑=白+1）',
    visVcPass: '★ VC 模式放行：黑 {b} / 白 {w}（子数不统一），可直接保存/加载',
    visVcArm: 'VC 模式已就绪：进攻方已预设为子数占优的一色 —— 点「VCF」或「VCT」开始算杀（不会自动开）',
    veSwapHint: '交换模式：点一颗黑子，再点一颗白子 → 这两子互换颜色；可连续交换，再点本键或按 Esc 退出',
    veSwapNext: '已选中 1 颗 —— 再点一颗对面颜色的子即互换',
    veSwapDone: '已互换 · 黑 {b} / 白 {w} · 可继续点选交换',
    veDelHint: '删除棋子：黑比白多一时可单删黑子，白与黑齐平时可单删白子；其余情况点对面颜色成对删',

    veDelVcHint: 'VC 模式 · 删除棋子：点击任意棋子**立即删除**，不限颜色、不限数量（撤销键可回退）',
    veFillVcHint: 'VC 模式 · 补子：点空点即落该色棋子，**不限数量**（黑子白子想补多少补多少，撤销键可回退）',
    visVcEditTip: 'VC 模式已开：黑白子数**不必相等**也可保存/加载；修改模式里「补充黑子 / 补充白子」**不限数量**、想补多少补多少，「删除棋子」**点哪删哪**（不再要求黑白数配平）。摆好的残局可保存到历史，打开即整盘首帧。',
    veDelPair: '这颗不能单删 —— 再点一颗**对面颜色**的子成对删除（再点它取消）',
    veDelDone: '已删除 {x} 处（黑 {b} / 白 {w}）',
    veGhost1: '已放预览{c}子 —— 再点一个空点放对面颜色',
    veGhost2: '再点任意空点 = 落定这一对并开始下一对；点棋盘外空白 = 只落定',
    veGhostB: '黑', veGhostW: '白',
    veAddBHint: '黑子开始：点空点放半透明黑子 → 再点空点放白子 → 点第三处/空白落定',
    veAddWHint: '白子开始：点空点放半透明白子 → 再点空点放黑子 → 点第三处/空白落定',
    veEdited: '已修改（黑 {b} / 白 {w}）· 可重新识别或直接加载到练习',
    veEditOn: '修改模式：右键棋盘也能弹出功能菜单',
    veEditOff: '已退出修改',
    veRightMenu: '右键菜单：选中后点这里的功能项',

    veFillB: '补充黑子', veFillW: '补充白子',
    veFillBHint: '补充黑子：点击空交叉点，一点补一颗黑子（补到黑与白齐平或多一为止）',
    veFillWHint: '补充白子：点击空交叉点，一点补一颗白子（补到白与黑齐平为止）',
    veFillBFull: '黑子已不比白子少，不用再补黑子（可改用「删除棋子」或「补充白子」）',
    veFillWFull: '白子已与黑子齐平，不能再补白子（再补就比黑子多了）',

    veFillGuideB: '白子比黑子多 {d} 颗 → 请点「补充黑子」补齐（一点补一颗）',
    veFillGuideW: '黑子比白子多 {d} 颗 → 请点「补充白子」补齐（一点补一颗）',

    visCode: '棋盘代码',
    visCodeCopied: '棋盘代码已复制',

    nbest: '分析点数', nbestHint: '至多 8 点（与「对局设置 · 分析点数」同一设置）',
    anIdle: '选一个功能键开始计算，结果会标在棋盘上',
    anRunning: '计算中…', anStopped: '已停止计算', anEmpty: '棋盘还是空的：先落几手再算',
    anDraft: '演算中…第 {r} 轮草稿',
    anDone: '第 {n} 手 · {ev} · 深度 {d}',
    anBest: '最佳', anBalance: '平衡',
    anBalBusy: '官方平衡搜索中…',
    anBalDone: '已给出 {n} 个平衡点：{list}',
    anBalEval: '（引擎判定这一手最平：|评估| ≈ {v}，≤ 50 才是官方平衡窗口内）',
    anBalOpenHints: [
      '官方指定开局只有 3 手（黑1 天元 · 白2 在 3×3 内 · 黑3 在 5×5 内），开局评估 3 个点最合理。',
      '天元是固定的第 1 手，不必评估；真正要搜的只有白 2 与黑 3 这两手。',
      '评估 4 个以上就已经走出开局阶段，评估分会明显不可靠。',
      '判「平」的口径是 |评估| ≤ 50（官方平衡窗口）；越大越偏，接近 200 就明显一边倒了。',
      '平衡点与规则绑定：有禁手（连珠）和无禁手算出的点不一样，结果只对当前所选规则有效。',
      '按塔拉山口-10 走满 5 手开局，才可以评估到 5 个平衡点。',
    ],
    anBalNoEngine: '平衡子不可用（原生平衡引擎没应答）—— 已按「绝不用对弈引擎顶替平衡点」的口径空手返回，请稍后重试',
    anBalFail: '平衡搜索失败：',
    anBalnSet: '平衡点数已设为 {n}（空盘固定 3）',
    anBalnHint: '平衡点数（1 或 2；空盘固定 3）',
    balStart: '平衡搜索开始：标记与相关路线随计算微调；再点「平衡点」停止（标记保留）',
    balRunStat: '平衡计算中 · 深度 {d} · 已用 {t}s',
    balStopShow: '停止',
    balRunTip: '停止平衡搜索（标记保留，按颜色落子后逐个消失）',
    balTip: '持续平衡搜索；再点一次停止（标记保留）',
    balOpenDone: '空盘：官方平衡开局 3 手已就绪 —— 按标记颜色自行落子，对上即消失',
    balKept: '（已停止：标记保留；下对颜色的那颗立即消失，没落对保留；从生成标记起的落子数达到点数后整层消失；撤回会恢复，撤到生成标记之前则整层消失）',
    balAllDone: '平衡点已全部对上号：标记已清空（撤回可恢复）',
    anBalLabel: '点数',
    anBalColor: '（蓝色 = 白子，紫色 = 黑子）',

    balCall: '平衡打点',
    balCallT: '按官方平衡搜索（YXBALANCE）自动叫点',
    balCallBusy: '官方平衡搜索中…',
    balCallDone: '已叫 {n} 个官方平衡点：{list}',
    balCallFail: '平衡搜索失败：',
    balSwapNow: '引擎判定：此际应换手',
    anBal1Off: '官方平衡一手：{list}',
    anBal2Off: '官方平衡两手：{list}',
    ofRegion: '超出本手的允许区域',
    taraSwapped: '已换手：双方交换颜色',
    taraSwapAi: 'AI 行使换手：颜色已交换',
    tagTara: '塔拉换手评估',
    taraYes: '换手',
    taraNo: '继续',
    anAfter: '两手后',
    guideYama: '黑1 → 白2 → 黑3', guideYamaEn: 'B1 → W2 → B3',
    guideSwap: '等待换色决定', guideSwapEn: 'awaiting swap',
    swapTtl: '交换完成 · 请选择你的先后手',
    swapFirst: '先手 · 执黑', swapSecond: '后手 · 执白',
    ruleName: {
      0: '无禁手', 1: '无禁手 · 长连不赢', 2: '连珠（有禁手）',
    },
    ruleHint: {
      0: '无禁手：连成五子（含长连）即胜。最自由。',
      1: '标准：长连不算赢，必须正好五子。',
      2: '连珠：黑方有禁手（三三/四四/长连），白方无禁手。',
    },

    ruleKept: '规则已切换为「{r}」：保留当前棋盘布局，直接按新规则继续（终局判定与禁手标记已重算）',

    fbBlocked: '禁手：黑方不能下在这里（三三 / 四四 / 长连）—— 盘上画红叉的点就是禁手点',
  },
  en: {
    title: 'Meter Gomoku',
    setup: 'Game setup', mode: 'Mode', side: 'AI plays', turn: 'Think time',
    secGame: 'Game', secEngine: 'Engine', secView: 'Display options', secCode: 'Position',
    secFoldTip: 'Click to fold / unfold this block',
    rule: 'Rules', cores: 'Threads', hash: 'Hash',
    weights: 'Weights', weightsHint: 'NNUE is sharper; classical is faster (better in fast games)',
    wNnue: 'NNUE (accurate)', wClassic: 'Classical (fast)',
    variant: 'Engine variant', vAuto: 'Auto (recommended)',
    vHintAuto: 'Auto: picks the fastest by ISA + measured throughput (recommended)',
    vHintBench: 'Measured fastest here: {v}',
    vHint512vnni: 'AVX-512 VNNI: wide vectors + int8 dot product, usually fastest on modern CPUs',
    vHint512: 'AVX-512: no int8-VNNI path; on par with VNNI on Zen4',
    vHintVnni: 'AVX-VNNI: 256-bit int8 dot product (some Intel CPUs)',
    vHint2: 'AVX2: no 512-bit path, notably slower with these weights (~1/3 speed)',
    vHintSse: 'SSE: oldest fallback, emergencies only',
    sysBench: 'measured fastest',
    candRange: 'Candidate range', maxDepth: 'Max depth', maxNodes: 'Max nodes',
    cr2: '0 · Narrowest (5×5)', cr2l3: '1 · Narrow (5×5+3)', cr3: '2 · Neutral (7×7)',
    cr3l4: '3 · Recommended (7×7+4)', cr4: '4 · Wide (9×9)', crFull: '5 · Widest (full board)',
    candRangeHint: 'Wider never misses a point but searches shallower in the same time',
    multiPv: 'Analysis points', multiPvHint: 'Max points shown by Analyze (same setting as the panel)',
    multiPvUnit: ' pts',
    mdNone: 'No limit', mnNone: 'No limit',
    phNone: 'No limit',
    phDepth: 'Integer 4 ~ 128, empty = no limit',
    phNodes: '0.1 ~ 4096 (in M), empty = no limit',
    coresHint: '{n} threads on this PC · max {m}',
    heatBest: 'Best', heatGood: 'Good', heatFair: 'Fair', heatPoor: 'Poor',

    sideAiB: 'AI plays Black', sideAiW: 'AI plays White',
    noNativeEngine: 'This machine does not support the native AI engine (a CPU with AVX2 is required); AI is unavailable',
    sideHintB: 'AI plays Black and opens; you play White',
    sideHintW: 'AI plays White; you play Black and open',
    sideHintBoth: 'AI vs AI: the AI plays both colours, you just watch - the centre button is the switch (stop / resume)',
    sideHintBothPlace: 'AI vs AI is armed, but the board-setup mode never moves on its own - switch to "Match" and it starts',
    spPause: 'Stop (pause AI self-play)',
    spResume: 'Resume AI self-play',
    sideHintNone: 'Both off: no AI — you play both colours yourself',
    turnAiBoth: 'AI vs AI · {c} to move',
    turnYouBoth: 'Your turn · {c} (both sides)',
    showNum: 'Move numbers', showNumHint: 'Mark each stone with its move number',
    showLog: 'Engine log', showLogHint: 'Show engine thinking / analysis log',
    showCode: 'Position code', showCodeHint: 'Show the position code box',
    showCoord: 'Coordinates', showCoordHint: 'Column letters / row numbers around the board',
    undoMark: 'Undo marker', undoMarkHint: 'After undo / redo, ring the position that just disappeared / was restored',
    anaDataOn: 'Analysis data shown',
    anaDataOff: 'Analysis data hidden',
    spCards: 'Window cards',
    dynTime: 'Dynamic time', dynTimeHint: 'Adjusts thinking time automatically: use the full per-move time while the match clock is ample, and stop a little earlier as it runs low',
    bgThink: 'Background thinking', bgThinkHint: 'While you think about your move, the engine keeps analysing in the background so it can reply faster once you play',
    bgThinkOffAi: 'auto-off while AI plays both sides', bgThinkOffBusy: 'paused while a calculation runs',

    rvNum: 'Numbers', rvNumHint: 'Mark each stone with its move number',
    rvKeyHint: 'Ctrl+Z previous · Ctrl+R restart',
    preview: 'Hover box', previewHint: 'Rounded box shown when hovering the board',
    fwd: 'Look-ahead',
    fwdIdle: 'Press "Look-ahead" to auto-play from this position to five-in-a-row',
    fwdRunning: 'Deriving… {k} moves',

    fwdEta: 'Computing - first move within {d}s (deeper global search), whole run {a}s ~ {b}s',
    anEta: 'Computing… expect within {s}s',
    fwdDone: 'Simulated to five-in-a-row ({n} moves) - engine self-play line, not a forced mate: hover a code to preview, click to commit',
    fwdCap: 'Stopped at {n} moves: the engine gave no legal point here (engine self-play line, not a forced mate; re-derives when the position changes)',
    fwdFull: 'Board is full after {n} moves without a five - a draw (engine self-play line, not a forced mate)',
    fwdVcf: 'VCF solved: {n} forcing fours win (every defence is forced) - hover a code to preview, click to commit',
    fwdVct: 'VCT solved: {n} continuous threats (fours / open threes) win - hover a code to preview, click to commit',

    fwdVcfHit: 'VCF win found: {n} moves; attacker: {c} (odd numbers = attacker, even = defender)',
    fwdVctHit: 'VCT win found: {n} moves; attacker: {c} (odd numbers = attacker, even = defender)',
    fwdVcfNone: 'No VCF (forcing fours) win exists for {c} (the chosen attacker) in this position',
    fwdVctNone: 'No VCT (continuous threats) win exists for {c} (the chosen attacker) in this position',
    fwdClear: 'Clear',
    markCleared: 'Cleared every analysis mark on the board (Live analysis / Balance picks / Scan def / Lookahead \u00b7 VCF \u00b7 VCT)',
    vcxPopTitle: 'Solver result',
    fwdAtkAuto: 'Attacker: auto - the side to move (mate puzzles: the majority side, as usual). The black/white frames are indicators only, not clickable',
    fwdAtkB: 'Attacker: Black (auto)',
    fwdAtkW: 'Attacker: White (auto)',
    fwdFindVcf: 'VCF', fwdFindVct: 'VCT',
    fwdFindRun: 'Searching {k}… (multi-worker + iterative deepening)',

    fwdProbing: 'Analysing the breakthrough: {r} ... (the first pass may take a moment, then it walks on; it switches to the kill sequence as soon as one exists)',
    fwdVcxLater: 'After {k} moves the attacker has a {r} win ({n} moves) - merged into the line, running on to five in a row',
    fwdFiveNoVcx: 'Reached five in a row in {n} moves - no VCF / VCT attacking chance for {c} ever appeared (engine line throughout)',
    fwdBlack: 'Black', fwdWhite: 'White',
    fwdOk: 'Commit',
    fwdLegend: 'Attacker indicators (not clickable): purple = black, light blue = white; auto = side to move (majority side in mate puzzles)',
    ten: 'Ten-call (10 candidates)',
    docTitle: 'Meter Gomoku',
    dragCard: 'Drag the title bar to move it; click the bar to fold / unfold the card',
    codeTip: 'Position code: lowercase column letter + row, moves concatenated (same format as gomocalc.com)',
    nMoves: '{n} moves',
    about: 'About', aboutClose: 'Close',
    aboutTip: 'Version, how to use, features and open-source licences',
    aboutGuide: 'How to Use',
    aboutGuideList: [
      { t: '1. Start a game', ps: [
        'Pick a mode in Game Setup: AI (the engine replies) / Free setup (you place stones, no AI at all) / Endgame (set up a position and study it).',
        'Thinking time = how many seconds the AI gets per move (sent to the engine in milliseconds). Longer time means a stronger move; the heat bands also widen with it.',
        'Two independent switches choose the AI sides: only "AI plays Black" -> you play White; only "AI plays White" -> you play Black and open the game; both on -> AI vs AI; both off -> no AI at all, you play both colours yourself.',
        'Click the board to place a stone. The centre button: when idle it asks the AI to play one move for whoever is on turn; while the AI is thinking it pauses.',
        '"Restart" clears the board; "Save" writes the current position into a local history file backup (the History panel entry is hidden in this version - use Previous / Next under the board to step through the game).',
      ]},
      { t: '2. Endgame mode (set up a position and study it)', ps: [
        'Three keys appear under the board: Confirm / Sequential / Free colour. Sequential = black and white alternate; Free colour = open the rounded box, pick Black or White and keep placing that colour - any count, any order (e.g. 30 black + 10 white).',
        'The picked colour key lights up: Black turns light purple, White turns light blue-white.',
        'Press Confirm (leftmost) to lock the position in: the key turns light green and reads "Confirmed"; from then on Restart returns to this position. Press it again to release and re-place.',
        'The AI never joins endgame mode (assist and heat are both off), and swap-style rules are greyed out - a set-up position needs no swap.',
      ]},
      { t: '3. Evaluation', ps: [
        '"Compute" deep-searches the position and marks the best point (press again to stop); "Multi-point" returns 2-8 candidates with rank and score in each badge.',
        '"Balanced 1" picks the candidate whose evaluation is closest to zero; "Balanced 2" plays each candidate out and reads the reply before choosing; "Scan analysis" runs the engine-native YXSEARCHDEFEND exactly as the Rapfi bundle does - no extra pass, the candidate range is widened to the whole board, and every empty point is searched continuously. Each percentage is the win rate of the side to move if it plays there (Black when Black is to move, White when White is). All rings share one fixed size; only the colour changes, in four steps measured against the best value of the frame: the original blue for the top band, then sea blue, light sky blue and white-blue, with opacity falling by band but never dropping below 75%. The search keeps deepening; "Stop analysis" keeps the last frame on the board until you play or press "Clear calc".',
        '"AI view" shows the AI candidates (circles with scores) only while it thinks, and clears the moment it moves.',
        '"Clear calc" sits next to "Compute": one press wipes whatever any card item left on the board - badges and scores from Compute / Multi-point / Balanced 1 / Balanced 2, the fixed rings and percentages of Scan analysis, and the numbers, dashed lines and code chain of Look-ahead / VCF / VCT. It clears marks only, never the position.',
        'The "Routes" panel sits under the analysis card: set the analysis points to N and N routes are laid out, each with the full engine PV (rank / depth / win rate / score plus the coordinate chain); hover a coordinate to preview up to that move, click to pin the line on the board (it survives search refreshes), click again to release it, and double-click a coordinate to play that route onto the board (gomocalc behaves the same way).',
        'The dashboard shows depth, speed, nodes, time and evaluation; the curve below tracks the whole game for both colours (the axis rescales itself).',
      ]},
      { t: '4. Look-ahead / VCF / VCT', ps: [
        '"Look-ahead" derives move by move and only ends when a real five-in-a-row appears - it never stops early on the engine verdict (worst case: the board fills up as a draw). The first move gets a deeper global search to find the breakthrough, and the hint shows an expected duration range.',
        '"VCF" = continuous-four mate search; "VCT" = four + open-three threat search. Both run the local solver (multi-worker, iterative deepening): a hit gives a forced win line, a miss says plainly that no such forced mate exists. With VCF/VCT selected it re-probes at every step and switches into the kill sequence as soon as one exists.',
        'Click the Black / White badge to force the attacker (your colour for attack training, the opponent for defence drills); click again to cancel.',
        'Preview stones are translucent and numbered; hover the code chain to preview up to that move, click a code to select it, then OK commits that stretch onto the board.',
        'Every derived move passes a must-answer check: complete a five if one exists, block the opponent five, and answer an open three when you have no four of your own - the defence never hands you a free win.',
      ]},
      { t: '5. Review', ps: [
        'The "Review" button launches the companion "Review and analyze" app (its own window and its own Rapfi engine process, so analysing a position never disturbs the trainer).',
        'The History entry has been removed from the top bar to keep the interface clean; to walk through a game inside the trainer, use Previous / Next and Reset below the board.',
      ]},
      { t: '6. Vision (Gomoku Vision)', ps: [
        'Upload or screenshot - the frame snaps to the board automatically, leaving a ~1/30 board margin so edge stones stay inside - then Recognize; the result is mirrored into a board code you can copy or load into practice.',
        '"Edit" fine-tunes by hand: swap B/W (click one black + one white), remove stones, fill black/white; Ctrl+Z undoes.',
        '"VC Mode" = mate-puzzle mode: unbalanced black/white counts are allowed, filling is unlimited and removal is free, with every rule spelled out in the left hint bar. Loading into practice switches to Endgame and only presets the attacker (the majority side) - the mate search never starts by itself, you press VCF or VCT.',
        '"Crop" lets you frame the picture before recognition; every upload is auto-saved into the picture drawer (oldest dropped past 150), with multi-select, delete and copy.',
      ]},
      { t: '7. Rules & appearance', ps: [
        'Rules: free-style (no forbidden), overline does not win, Renju (double-three / double-four / overline forbidden), Swap-1, Yamaguchi and Taraguchi-10; look-ahead and mates follow the chosen rule. Swap-style rules open a small popup to pick first or second.',
        'The interface language is switched only in Settings (中文 / English) and is synced to every window, including Review and analyze; "Themes" opens the theme page (20 themes plus a custom palette); right-side cards can be dragged to reorder and folded with the dash, and the layout is remembered.',
      ]},
      { t: '8. Link mode (play in another app)', ps: [
        'Open and select: press "Link" on the top bar to open the Link window, click "Select board" and drag a rectangle over the target board, then press "Recognize" on its title bar. The box turning teal with L-shaped corner brackets and anchors means success. Recognition runs silently in the background (inter-frame pixel diff: no work at all while the board is still, re-read only when something changes), so the frame colour never flickers.',
        'Who does what: the Link window owns recognition and the AI; the main board only mirrors the recognised position and the AI-side settings - it never evaluates and never drops a stone, so the two windows can never fight over the same search.',
        'AI side and thinking time: "AI plays Black" / "AI plays White" are mutually exclusive, and the choice is mirrored unconditionally into Game Setup in the main window; Thinking time is mirrored the same way.',
        'Auto drop: with it on, the app thinks as soon as the opponent moves and plays for you through a three-stage simulated click (PostMessage straight to the target window, then SendInput, then a real click as the last resort). Your physical mouse is never touched. It switches off when the game ends (five in a row).',
        'Balance: pressing it automatically cancels any selected AI side first (they would interfere). The "Points (N)" key right next to it cycles 1-3 and sets how many balance points are marked. On an empty board it uses the official opening formula (Renju and freestyle never mix); with stones present it runs the native YXBALANCETWO paired search repeatedly: 1 point = the first move of one pair, 2 points = one pair, 3 points = the first three of two pairs, and reports the evaluation (only |eval| <= 50 counts as balanced). It works at any move number, not just the opening. Markers stay in the recognition frame and the balance engine is released immediately. On the main board a marker clears only when a stone of its own colour lands on it; the link window is different - marks never drop one by one by colour, the whole layer disappears at once once as many new stones as the point count have been played since the picks were made (the overlay always stays above the recognised board, yet is excluded from screen capture). Undo restores it, and undoing past the picks on the main board clears it for good.',
        'Balance + Auto drop in order: press Balance first and turn Auto drop on; when the calculation finishes the points are played automatically in order (exactly like the standalone assistant). If Auto drop is switched on later, they are played in order the moment it is switched on. Auto drop cooperates at any move number.',
        'Swap evaluation: a separate feature from Balance; it scores the current swap position so you can judge whether to swap.',
        'On-board marks: the suggested move is a sky-blue ring; balance points are purple (Black) / blue (White) rings numbered 1, 2, 3. All of them are drawn inside the recognition frame at the matching intersections and are excluded from screen capture, so they are never misread as stones.',
        'Closing: closing the Link window restores your own mode and settings in the main window; play, computation and everything else keep working as before.',
      ]},
    ],
    updLine: 'Latest version: ', updPwd: 'password',
    checkUpdate: 'Get latest version',
    updateOpened: 'Download page opened, password {p} copied',
    aboutVer: 'Version', aboutFeat: 'Features', aboutOss: 'Open-source components', aboutLic: 'Licence',
    aboutUpdates: 'Recent updates',
    aboutUpdateList: [
      { v: '4.52', items: [
        'Review app: the Routes panel is a taller complete inner block with no nested scrollbar, and the Forward section is hidden; paired bars now merge one black and one white move into a single column, with the move number as the main label',
        'Chart hover info moved to the status box above; idle curve labels are larger and kept away from the line; the selected stone gets a glowing dashed ring',
        'The Settings button text is sky blue; the left control dock is 0.9x its previous width; the UI brand is now Meter',
        'Full Chinese/English switching (the 中 / EN button in Settings or the review dock); adapted to low-resolution screens and Windows 10 or later',
      ]},
      { v: '4.51', items: [
        '"Full board" is now "Scan analysis": the candidate range is no longer forced open, it follows the reference bundle - only the area covered by your candidate range is scanned, so the shape follows the stones instead of being a fixed geometry',
        'Balance rings are thin solid lines filled with translucent violet (Black) or sky blue (White), with the win rate, score and pick number clearly readable inside',
        'The Routes panel is twice as tall, its scrollbar loses the arrow buttons and uses the plain thin style, and the "hover to preview" hint is gone',
        'Coach view removed; the Homepage button in About now sits on the title row',
      ]},
        { v: '4.50', items: [
        '"Defend scan" is now "Scan analysis" and follows the reference bundle exactly: no extra pass, the candidate range is the whole board, and each point reads the win rate of the side to move playing there (Black when Black is to move, White when White is)',
        'Full-board rings keep one fixed size and are coloured in four steps against the best value of the frame (blue, sea blue, light sky blue, white-blue), with opacity never dropping more than 25%',
        'Balance picks are limited to 1 or 2; the ring now matches the web calculator - win rate on top, score below, the pick number as a small badge on the upper-left rim, dashed ring',
        'New "Routes" panel under the analysis card: one line per analysed point, each showing the engine\'s full PV; hover a coordinate to preview up to that move, click to pin the line on the board',
      ]},
      { v: '4.48', items: [
        'New "Jade" stone material (layered pale tints with a glass-like sheen); realistic stones also cast a soft contact shadow. The board renders at 2x supersampling, so stones, move counters and grid lines are visibly sharper',
        'New "Dynamic time" switch under Game: trivial positions get less time, hard ones up to +15%, forced wins only 40% - the saved seconds go into a time bank for later moves. Turn it off to think exactly the configured number of seconds',
        'Fixed forced-win / forced-loss positions that sometimes took very long while the depth display stayed at 0 (24 empty iterations after a mate, and START_DEPTH resuming above what the hash could support)',
        'Option labels in the settings window are sky blue now (they fall back to black or white when the page colour is close to it); the three window-card switches gained a titled "Window cards" frame',
        'The Font -> stones row no longer overflows at the Medium / Large font sizes - the button groups now fill the row exactly; move-counter sizes were reduced by one step',
      ]},
      { v: '4.47', items: [
        'The settings window is now a standalone master panel: always on top, fixed 1:1.618 ratio that scales with the screen, pre-created at boot (opens instantly), minimizes straight into its own taskbar entry; the splash shows only Gomoku Settings',
        'Two-way live sync between the main and settings windows: switching AI sides there makes the engine move immediately; threads / hash / candidate range / analysis points / theme / language apply to every window at once. Opening a link session no longer reshapes the main window and no longer keeps its own settings archive - link AI parameters start from the main window\'s current settings',
        'The board-foot settings button is gone (the top-bar key is the only entry); the colour reset key no longer wraps',
        'Board lines / coordinates are device-pixel aligned (crisp near-black), the position-code box moved under the engine dashboard log, move numbers on by default (Noto Serif SC)',
        'Analysis is one single toggle (the board-foot key and the analysis card share state); the balance point now runs one continuous search with live paired marks - tap again to play them out',
      ]},
      { v: '4.46', items: [
        'Recognition params now really take effect: if any of the five thresholds (grey level, black / white offset, black / white percentage) differs from its default, the strict path is used - results follow exactly what you set, and the whole fallback chain (relaxed re-read, home-grown reader, local-contrast pass) no longer silently overrides it; the fallbacks only run while every value is still at its default',
        'Background thinking rebuilt on the engine-native pondering used by the official bundle - while it is on, the engine is already working out your reply during the opponent turn; while it is off the engine stops the moment it moves instead of spinning idle (a major source of constant high CPU)',
        'New "style (caution)" selector in Game settings with six steps: 0 most aggressive (5x5 candidate range) ... 5 most cautious (whole board), default 3 (the officially recommended step), each step explained; a "Multi-PV" row (1-8, default 3) joins it in the same card',
        'The analysis-point count and Multi-PV share one value and stay in sync both ways; it now also feeds multi-point analysis, look-ahead deep search (floor lowered to 1-2) and the candidate cap of the defence scan',
        'Engine variant auto-bench fixed: it used to pick avx2 as fastest by mistake and now picks the genuinely fastest variant from measured nps',
        'Candidate de-duplication moved down to the engine reply layer: each point appears once, duplicate ranks are gone',
        'Game settings cards are grouped: only the Engine section (candidate range / analysis points / threads / hash) uses the dashed frame',
        'All placeholders filled in for the English UI ({n} / {p} no longer leak); fixed occasional lost lines in concurrent logging',
      ]},
      { v: '4.43', items: [
        'Vision adapts far better to real pictures: dark and light board themes, rotated screenshots, photos of a screen, low-contrast and blurry images all read now - a third "local contrast" reader judges each intersection against its own background, board search climbs a ladder (3x3 blur, CLAHE equalisation, 1.5x upscale), and a geometry check takes over when the grid does not line up',
        'Vision "Recognition params": opening the panel hides the position-code box automatically, and the hint line is a fixed-height dashed box - dragging the sliders no longer makes the column jump',
        'UI assets are now one ui.pak instead of many .enc files - antivirus products no longer mistake the encrypted documents for ransomware and delete them (which used to leave a blank window); if the file really is missing, a diagnostic page explains how to whitelist and reinstall',
      ]},
    ],
    aboutApp: 'Meter Gomoku',
    aboutFeatList: [
      'Three modes: play the AI / free placement / endgame (set up a position and Confirm it; Restart returns to it)',
      'Look-ahead that runs to a real five-in-a-row; local VCF / VCT mate solver (multi-worker, iterative deepening)',
      'Evaluation: Compute / Clear calc / Multi-point / Balanced 1 or 2 / Scan analysis, plus AI view and the Routes panel',
      'Eval curve with a self-rescaling axis up to +/-1200; dashboard with depth / speed / nodes / time',
      'Three rules: freestyle / overline-loses / Renju (forbidden moves)',
      'Vision: screenshot or upload with auto board snapping, VC mate-puzzle mode, manual editing (swap / remove / fill / crop) and a picture drawer',
      'Review: the "Export" key under the board builds a Word report (1000x1000 board render, position code, per-move win-rate / eval table); "Review" on the top bar launches the companion review app',
    ],
    aboutKeys: 'Keyboard shortcuts',
    aboutKeysList: [
      ['Ctrl + C', 'Copy the current position code'],
      ['Ctrl + V', 'Paste a position code (validated first)'],
      ['N', 'Clear the board / start a new game'],
      ['A / ←', 'Step back 1 move'],
      ['D / →', 'Advance 1 move'],
      ['W / ↑', 'Advance 5 moves'],
      ['S / ↓', 'Step back 5 moves'],
      ['Q', 'Rotate the board 90° counter-clockwise'],
      ['E', 'Rotate the board 90° clockwise'],
      ['Z', 'Toggle move numbers'],
      ['X', 'Toggle board coordinates'],
      ['C', 'Toggle analysis data'],
      ['Space', 'Start / resume / pause analysis'],
    ],
    aboutOssList: [
      ['Rapfi', 'Gomoku / Renju engine core (native build, rapfi-native, shipped with this app)', 'GPL-3.0'],
      ['OpenCV', 'Board and stone recognition (statically linked into GomokuVision.exe, no extra DLL)', 'Apache-2.0'],
      ['Microsoft WebView2 Runtime', 'Desktop UI runtime (provided by Windows / Edge, not distributed with this app)', 'Proprietary'],
    ],
    aboutOssNote: 'Note: the table lists only third-party components that ship with this app or are required at runtime. Development-only scripts and their dependencies (NumPy, Pillow, ...) run on the build machine and are not distributed with this app, so they are not listed here.',
    aboutLicText: 'The interface and companion code of this app are released under the MIT licence. The playing core Rapfi is released under GPL-3.0; this app calls it as a separate process over a local pipe (no port is opened), communicating only through messages, and is not merged with it into a single work. When redistributing Rapfi together with this app you must keep its licence and the way to obtain its source (available from its upstream repository, dhbloo/rapfi). OpenCV, used for recognition, is statically linked into GomokuVision.exe under Apache-2.0. The Microsoft WebView2 Runtime is provided by Windows / Edge under its own terms and is not distributed with this app. Copyright and licensing of each component above remain with its respective authors.',
    engine: 'Engine', depth: 'Depth', speed: 'Speed', nodes: 'Nodes', time: 'Time',
    calcOn: 'Thinking', calcIdle: 'Idle',
    tagAiMove: 'AI move', tagAssist: 'Hint', tagHeat: 'Heat map', tagCoach: 'Coach',
tagDefend: 'Defence scan', tagCalc: 'Evaluate', tagNbest: 'N-best',
    tagLiveAna: 'Live analysis', tagBg: 'Background thinking', liveAna: 'Analyze', liveAnaStop: 'Stop analysis',
    liveAnaBan: 'AI self-play: both sides are played by AI - no user side to analyze',
    liveAnaRun: 'Live analysis · deep search · depth {d}',
    anCalcRun: 'Eval · continuous deep search · depth {d}',
    anNbestRun: 'Multi-PV · continuous deep search · depth {d}',
    liveAnaStopped: 'Stopped · depth {d} · markers and eval kept from the stop moment',
    btnAiside: 'AI side', btnSet: 'Settings', pinFix: 'Pin',
    numOn: 'Numbers: On', numOff: 'Numbers: Off',
    codePasteBad: 'Paste failed: invalid position code, board unchanged',
    codePasted: 'Position code pasted: {n} moves',
    codeCopied: 'Whole position code copied: {n} moves',
    codeCopyEmpty: 'The board is empty - nothing to copy',
    pinFixTtl: 'Pin this card: it stays when other cards are opened from Settings',
    pinCloseTtl: 'Unpin and close this card',
    setWin: 'Settings', setLang: 'Language', pinOff: 'Unpin',
    cardOnTtl: 'Shown on the main screen - click to hide',
    cardOffTtl: 'Hidden - click to show on the main screen',
    langTip: 'Click to switch to 中文',
    setHint: 'Tick a card to show it on the main screen, next to the board.',
    setGrpUi: 'Interface', setGrpShow: 'Shown on the main screen',
    setDescLang: 'Interface language: 中文 / English',
    setDescColor: 'Theme, stones and background',
    setDescFont: 'Font size; UI, log and stone-number typefaces',
    display: 'Display', other: 'Other', engineNav: 'Engine',
    spAbout: 'About', spAboutTtl: 'About',
    raApp: 'Meter Gomoku · Review & Analyze',
    raTag: 'Standalone gomoku review and analysis tool',
    raGuideList: [
      { t: '1. Set up the position', ps: ['Play stones directly on the board, or paste a position code into the box on the left; the title row keeps a live count of black / white stones.'] },
      { t: '2. Start analyzing', ps: ['Set Analysis time (one decimal is supported) and From move, then press Analyze on the left or below the board. Every stone is searched as a whole new position, giving the mover\'s win rate / score at that move.'] },
      { t: '3. Read the results', ps: ['In Both mode each bar is one stone: the value above is the mover\'s win rate / score, the label below is the move number, and the thin frame follows the mover\'s colour (purple / sky blue). The curve shows the whole game; hover to link back to the board.'] },
      { t: '4. Review controls', ps: ['Below the board: Previous / Next / New game plus rotate, flip and shift. These transforms are isomorphic, so existing analysis results stay valid.'] }
    ],
    raFeatList: [
      'Whole-board evaluation for every stone: each new move is searched afresh; black and white win rates are complementary',
      'Bars / curve: one bar per move, colour-coded sides, hover linked to the board',
      'Analyze Both / Black only / White only',
      'Board transforms: rotate, flip, shift - results remain valid',
      'Position code: copy / paste / load in one click',
      'Language is switched only in Settings and synced to every window'
    ],
    raUpdateList: [
      { v: '4.52', items: [
        'Both mode now draws one bar per stone: the mover\'s win rate / score on top, the move number below',
        'Each bar is wrapped in a thin purple / sky-blue frame and filled with complementary black / white shares',
        'Settings moved to the left of the title row; black / white stone counts centered in that row',
        'Analysis time accepts one decimal place',
        'Previous / Next / Restart and rotate / flip / shift added below the board; "Reset" renamed to "Restart"',
        'Analyze now has a thin sky-blue border; each control takes half the dock width, with longer number inputs'
      ]}
    ],
    font: 'Font', fontTtl: 'Font settings', fontSize: 'Font size',
    fontSmall: 'Small', fontNormal: 'Normal', fontLarge: 'Large', fontCur: 'current',
    fontTabUi: 'System', fontTabLog: 'Hints', fontTabNum: 'Stones',
    fontOk: 'OK', fontApplied: 'Applied',
    fontPickHint: 'Pick a face above, then press OK',
    fontNumS: 'S', fontNumM: 'M', fontNumL: 'L',
    fontWeight: 'Weight', fontWLight: 'Light', fontWNormal: 'Regular', fontWMedium: 'Medium',
    fontWBold: 'Bold', fontWBlack: 'Black', fontItalic: 'Italic',
    fontStoneReal: 'Real', fontStoneJade: 'Jade', fontStoneFlat: 'Flat',
    fontSampleUi: 'Setup · Live analysis · Eval  Meter Gomoku 0123456789',
    fontSampleLog: 'Engine: Rapfi · depth 24 · nodes 4.5M · 1.92s',
    fontSampleNum: '1 2 3 4 5 6 7 8 9 10',
    fontDefault: 'System default',
    setDescEngine: 'Depth, speed, nodes, position code',
    setDescAnalysis: 'Live analysis, balance, scan defence',
    setDescSetup: 'Mode, think time, rules, engine knobs',
    aiSideB: 'AI Black', aiSideW: 'AI White', aiTurnLbl: 'Think time',
    tagBal1: 'Balance 1', tagBal2: 'Balance 2', tagFwd: 'Look-ahead', tagTen: 'Ten-call',
    eval: 'Eval', best: 'Best', curve: 'Eval curve', blackCurve: 'Black', whiteCurve: 'White',
    score: 'Score', winRate: 'Win rate',
    history: 'History', saved: 'Saved', openDrawer: 'History',
    saveSel: 'Save selected', delSel: 'Delete', openSel: 'Open', closeDr: 'Close',
    selAll: 'Select all', selNone: 'Clear',
    drTip: 'Tick some games, then "Save selected" -> they live forever under "Saved"',
    drExp: 'Export', drImp: 'Import',
    ctxOpen: 'Open in review', ctxRename: 'Rename', ctxExport: 'Export this game',
    ctxToSaved: 'Move to "Saved"', ctxDel: 'Delete',
    namePh: 'Name this game',
    expNone: 'Nothing to export',
    expOne: 'Exported 1 game as txt (choose the path in "Save as")',
    expDone: 'Exported {n} games as txt (choose the path in "Save as")',
    impDone: 'Imported {n} games into history',
    impNone: 'No readable position code in that text (one game per line, like h8h9g7…)',
    impFail: 'Cannot read that txt',
    renamed: 'Renamed',
    code: 'Position code', copy: 'Copy', paste: 'Paste', load: 'Load',
    pasteLoad: 'Paste and load (Enter also loads)',
    copied: 'Position code copied', codeLoaded: 'Position code loaded', clipEmpty: 'Clipboard is empty',
    codeBad: 'Cannot read the position code: it looks like h8h9g7 (lowercase column letter + row, moves concatenated)',
    reset: 'Restart', redo: 'Redo',
    play: 'Play', pause: 'Pause',
    recite: 'Recite', replay: 'Replay', exit: 'Exit review',
    review: 'Review', prev: 'Back', next: 'Forward', savePos: 'Save position',
    rotTtl: 'Rotate stones 90° clockwise (axes stay put)', mirrorTtl: 'Flip stone layout',
    shiftTtl: 'Shift position', shiftBtnTtl: 'Shift position (move all stones by one cell)',
    mvFv: 'L·R', mvFh: 'U·D', mvD1: '╲', mvD2: '╱',
    mvFvT: 'Flip left-right', mvFhT: 'Flip up-down',
    mvD1T: 'Diagonal flip (top-left↔bottom-right)', mvD2T: 'Diagonal flip (top-right↔bottom-left)',
    mvUpT: 'Shift all stones up by one cell', mvDownT: 'Shift all stones down by one cell',
    mvLeftT: 'Shift all stones left by one cell', mvRightT: 'Shift all stones right by one cell',
    closeTtl: 'Close',
    layoutRV: 'Cannot change layout in review mode', layoutBusy: 'AI is thinking — try again shortly',
    shiftOOB: 'A stone would leave the board — cannot shift that way',
    posSaved: 'Position saved as PNG', posSaveFail: 'Save failed',
    pause: 'Pause', resume: 'Resume', assistHint: 'Click: AI computes and plays one move for you',
    reciteHint: 'Recite mode: place the next move from memory; mistakes get a pink ring.',
    miss: 'Missed', turnBlack: 'Black to move', turnWhite: 'White to move',
    turnYou: 'Your turn', turnAi: 'AI to move',
    over: 'Game over', thinking: 'AI thinking…', paused: 'Paused', youWin: 'You win', youLose: 'AI wins',
    analyzing: 'Analyze mode: no auto-move, candidates + heatmap only',
    modePlace: 'Free placement',

    modeEndgame: 'Endgame',
    egSeq: 'Sequential', egFree: 'Free color', egB: 'Black', egW: 'White',
    egFreeOn: 'Free {c}',
    egHint: 'Endgame mode: no AI involved - the board is exactly what you place. "Sequential" = black and white alternate; "Free color" = pick black or white in the small rounded box and keep placing that colour (any count, any order - e.g. 30 black + 10 white). The placed position is the first frame; save it to History or start studying right away.',

    egOk: 'Confirm', egOkOn: 'Confirmed',
    egLockedHint: 'Endgame confirmed and switched to Free setup: "Restart" returns to this position, it is the first frame in History (marked Endgame), and Recite starts from it. Go back to Endgame mode to re-place.',
    egDash: 'Endgame: place the position yourself (no AI)',
    egDashLocked: 'Endgame confirmed · Restart returns to it',
    offline: 'AI engine not ready yet (first start loads the model). Retrying automatically.',
    offlinePill: 'Engine offline · retrying…',
    rvSpeedTtl: 'Step interval 0.5–5 s',
    closeCard: 'Close card',
    rvFree: 'Review · free placement (no AI)',
    rvWindow: 'Review · board only',
    rvPure: 'Review · place stones yourself (no AI, no forbidden-move rules)',
    rvFromHist: 'Review · game opened from history',
    rvNothing: 'Board is empty: place a few stones first, or pick a game in History',
    srcLocal: 'Local', srcDesktop: 'Desktop', srcBookmark: 'Bookmark',
    theme: 'Dark', theme2: 'Light', themeCustom: 'Custom',
    color: 'Themes', cpClose: 'Close', cpReset: 'Reset',
    cpTheme: 'Theme', cpTarget: 'Apply to', cpBoard: 'Board', cpPage: 'Background',
    cpHex: 'RGB code', cpPreset: 'Presets',
    cpCustom: 'Custom', cpBackThemes: 'Back to themes',
    cpThLight: 'Light', cpThDark: 'Dark',
    cpThPaper: 'Paper', cpThCeladon: 'Celadon', cpThMist: 'Mist', cpThBluegray: 'Blue Gray',
    cpThDune: 'Dune', cpThTundra: 'Tundra', cpThDusk: 'Dusk', cpThWalnut: 'Walnut',
    cpThPine: 'Pine', cpThWine: 'Wine', cpThInk: 'Ink', cpThMauve: 'Mauve',
    cpThSlate: 'Slate', cpThNavy: 'Navy', cpThSilver: 'Silver', cpThGraphite: 'Graphite',
    cpThDawn: 'Dawn', cpThAurora: 'Aurora',
    cpThLatte: 'Latte', cpThBamboo: 'Bamboo', cpThLotus: 'Lotus', cpThLavender: 'Lavender',
    cpThApricot: 'Apricot', cpThJade: 'Jade', cpThClay: 'Clay', cpThFog: 'Fog',
    cpThGlacier: 'Glacier', cpThWheat: 'Wheat', cpThPlum: 'Plum', cpThForest: 'Forest',
    cpThIndigo: 'Indigo', cpThCocoa: 'Cocoa', cpThRosewood: 'Rosewood', cpThOcean: 'Ocean',
    cpHintB: 'Tuning the board colour; grid, star points and axes follow automatically',
    cpHintP: 'Tuning the page background; cards and text follow the brightness',
    cpBad: 'Cannot read that colour: use #rrggbb or rgb(r,g,b)',
    cards: 'Cards', cardsHint: 'Pick the panels shown right of the board',
    cardSideL: 'L', cardSideR: 'R',
    analysis: 'Analysis',
    anCalc: 'Analyze', anStop: 'Stop', anDefend: 'Scan', anStopScan: 'Stop',
    anNbest: 'Multi-point', anBal: 'Balance picks', anBaln: 'Points', anBalBtn: 'Balance',
    anDefendDone: 'Scanned {c} points: higher % = more urgent (W = to win, L = to lose)',
    anDefendRefine: 'Deepening… round {r} · {t}s each',
    anDefendStable: 'Converged: result stable',
    anScanRun: 'Scan analysis · scanning… depth {d} · {c} points (% = win rate if the side to move plays there)',
    anScanFrozen: 'Analysis stopped: last frame kept ({c} points) — cleared by a move / Clear calc',
    rtTitle: 'Routes',
    rtLegend: 'Score = engine eval (positive = that row’s first side is ahead) · Depth = completed full iteration (d value) · Win rate = view of the side playing that row’s first move',
    rtEmpty: 'Run Multi-point / Analyze / Balance and every point gets its own related route here',
    rtWin: 'win',
    rtScoreTip: 'Score: the engine eval value (not a win rate; positive = the row’s first side is ahead; |score| ≤ 50 is the official balance window)',
    rtDepthTip: 'Depth: how deep the completed full iterations went (d25 = 25 iterations finished)',
    rtWinTip: 'Win rate: converted for the side playing that row’s first move (engine WINRATE or derived from the score)',
    balPtBtn: '{n} pt',
    balPtHint: 'Balance point count: click to cycle 1 ⇄ 2 points (3 fixed on an empty board)',

    shell: 'Search',
    shell: 'Search',
    sysCpu: 'CPU', sysCore: 'Cores', sysIsa: 'ISA', sysMem: 'Memory', sysUse: 'used',
    sysOs: 'OS', sysDisk: 'disk free', sysAvail: 'free',
    sysNative: 'Native', sysWasm: 'Web', sysUnknown: 'unknown',
    hmExcl: 'Active', hmExclVal: 'the whole {m}MB goes to the running event (move / analysis)',
    hmFloor: 'Idle', hmFloorVal: 'other lanes keep 64MB each',
    hmUse: 'Usage', hmSum: 'Total', hmPct: 'of RAM',
    abSys: 'System', abSysNone: 'No host system info yet',
    abSysCpu: 'CPU', abSysIsa: 'ISA', abSysMem: 'Memory',
    abSysCores: '{p}C {l}T', abSysCache: 'L1 {a} · L2 {b} · L3 {c}',
    abSysUsed: '{u}% used · {a} free', abSysEngine: 'Engine build',
    fwdAiOff: 'Look-ahead took over the engine: AI auto-play paused (restored on close)',
    vis: 'Vision',
    visTitle: 'Vision · turn board pictures into positions',
    visTtl: 'Turn board pictures into positions',
    visHint: 'Multi-select supported (up to 150); paste with Ctrl+V in the preview frame; a small picker pops up for screenshots',
    visBoxHint: 'Type or paste a position code here (e.g. h8h9g7…, Enter to load)\nor paste a board image with Ctrl+V',
    visBoxHintCode: 'Position code (edit + Enter to re-parse; Ctrl+V for an image)',
    visCodeBad: 'Code not recognized: expected "letter+number" pairs like h8h9g7i6',
    visDelTitle: 'Remove current',
    visUpload: 'Upload images', visShot: 'Screenshot',

    visCrop: 'Crop', visCropTitle: 'Crop image', visCropHint: 'Drag to select the region to keep',
    visCropReset: 'Reset', visCropCancel: 'Cancel', visCropOk: 'OK',
    visCropNone: 'No image to crop - upload one or take a screenshot first',
    visCropSmall: 'Selection too small - drag a larger rectangle',
    visCropDone: 'Cropped ({w} x {h})', visCropFail: 'Crop failed - the image may be broken',
    visRec: 'Re-recognize', visLoad: 'Load to practice',
    visRc: 'Recog params', visRcGeneral: 'General', visRcCancel: 'Cancel', visRcOk: 'OK',
    visRcOn: 'Recognition params: dragging a slider re-recognizes instantly (live preview) and saves automatically; "General" restores defaults, "Cancel" reverts to the values from when the panel was opened',
    visRcOff: 'Recognition params collapsed (the 5 thresholds still apply at their current values)',
    visRcGeneralMsg: 'General recognition params restored (engine defaults)',
    visRcOkMsg: 'Recognition params confirmed',
    visRcCancelMsg: 'Changes cancelled - recognition params reverted to the values from when the panel was opened',
    visShotBusy: 'Pick a capture mode (popup on screen)…',
    visShotFail: 'Capture failed: nothing to grab on screen',
    visWorking: 'Recognizing…',
    visBad: 'No board or stones found: the picture may be blurry or the board too small; try a sharper one where the board fills more of the frame',
    visNoStones: 'Board found but no stones read: the picture may be blurry, or stones lack contrast against the board',
    visRetry: 'Vision engine did not answer — retrying automatically…',
    visTimeout: 'Vision engine timed out (retried once): click 重新识别 / Recognize, or try a sharper picture',
    visLowRes: 'Low-resolution picture ({w}×{h}); recognition may be inaccurate',
    visOk: 'Recognized {b} black and {w} white stones',
    visCountBad: 'Imbalanced stones (black {b} / white {w}): Save / Load disabled - use Edit to make black=white or black=white+1',
    visVc: 'VC Mode', visVcTip: 'Mate-puzzle mode: unbalanced stone counts may be saved/loaded (VCF/VCT diagrams often have far more black than white); loading only presets the attacker - you start the mate search yourself with VCF / VCT',
    visVcOn: 'VC Mode ON: unbalanced counts may be saved/loaded; after loading, press VCF or VCT yourself to start the mate search (attacker defaults to the majority side)',
    visVcOff: 'VC Mode OFF: stone-count check restored (black=white or black=white+1)',
    visVcPass: 'VC Mode allows: black {b} / white {w} (unbalanced) - save/load enabled',
    visVcArm: 'VC Mode ready: attacker preset to the majority colour - press VCF or VCT to start the mate search (nothing runs automatically)',
    visSuspect: 'The picture may be blurry — result may be inaccurate, please double-check; ',
    visPartial: 'The board may be incomplete (partial view), stones loaded centered; ',
    visNone: 'Upload a picture or take a screenshot first',
    visLoaded: 'Sent to the practice window',
    visName: 'Vision capture',
    visSrc: 'Vision',

    visPillTip: 'Open the picture drawer (pick / remove)',
    visDrawerTtl: 'Pictures',
    visDrawerClose: 'Close drawer',
    visVdTip: 'Click a thumbnail to select · ✕ removes · click blank to upload',

    visSel: 'Select', visSelAll: 'All', visDelSel: 'Delete',
    visSelOn: 'Multi: on', visSelOff: 'Select',
    visSelTip: 'Click = check · Ctrl+click = multi · Shift+click = range · Ctrl+A = all',
    visCopy: 'Copy picture',
    visCopied: 'Picture copied to clipboard',
    visCopyFail: 'Copy failed: not a picture',

    visOpenApp: 'Open in the system image viewer',
    visOpenTip: 'Double-click a picture to open it in the system default viewer',
    visNoSel: 'Check some pictures first ("Select" or Ctrl+click)',
    visDelDone: 'Deleted {n} picture(s)',
    visEdit: 'Edit',
    veSwap: 'Swap B/W', veDel: 'Remove stones', veAdd: 'Add stones',
    veAddB: 'Black first', veAddW: 'White first',
    veSwapHint: 'Swap mode: click a black stone, then a white stone - the two swap colors; repeat as you like; click this button again or press Esc to exit',
    veSwapNext: '1 selected - click a stone of the other color to swap',
    veSwapDone: 'Swapped - black {b} / white {w} - keep clicking to swap more',
    veUndo: 'Undo', veUndoNone: 'Nothing to undo',
    veDelHint: 'Remove stones: single black allowed when black = white+1, single white allowed when white = black; otherwise click the opposite color to remove a pair',

    veDelVcHint: 'VC mode · Remove: click ANY stone to delete it at once - any colour, any count (Undo to revert)',
    veFillVcHint: 'VC mode · Add: click an empty point to drop that colour - as many as you like (Undo to revert)',
    visVcEditTip: 'VC mode is on: black/white counts need NOT match to save/load; in Edit mode "Add black / Add white" are UNLIMITED and "Remove stones" deletes ANY stone (no balancing required). Save the endgame to History - it opens as a full-board first frame.',
    veDelPair: 'This stone cannot go alone - click a stone of the OPPOSITE color to remove the pair (click it again to cancel)',
    veDelDone: 'Removed {x} spot(s) (black {b} / white {w})',
    veGhost1: 'Ghost {c} placed - click an empty point for the opposite color',
    veGhost2: 'Click any empty point to commit this pair and start the next; click outside the grid to commit only',
    veGhostB: 'black', veGhostW: 'white',
    veAddBHint: 'Black first: click an empty point for a ghost black - another for white - a third point / blank commits',
    veAddWHint: 'White first: click an empty point for a ghost white - another for black - a third point / blank commits',
    veFillB: 'Add black', veFillW: 'Add white',
    veFillBHint: 'Add black: click empty intersections to add black stones one by one (until black = white or white + 1)',
    veFillWHint: 'Add white: click empty intersections to add white stones one by one (until white = black)',
    veFillBFull: 'Black already outnumbers white - no more black needed (try Remove stones or Add white)',
    veFillWFull: 'White is level with black - cannot add more white',
    veFillGuideB: 'White has {d} more than black - click "Add black" to fill in (one per click)',
    veFillGuideW: 'Black has {d} more than white - click "Add white" to fill in (one per click)',
    visCode: 'Board code',
    visCodeCopied: 'Board code copied',
    veEdited: 'Edited (black {b} / white {w}) · re-recognize or load to practice',
    veEditOn: 'Edit mode: right-click the board for the same menu',
    veEditOff: 'Edit mode off',
    veRightMenu: 'Right-click menu: pick an action',
    nbest: 'Points', nbestHint: 'Up to 8 (same setting as Analysis points in Game settings)',
    anIdle: 'Pick a button to compute; results are drawn on the board',
    anRunning: 'Computing…', anStopped: 'Stopped', anEmpty: 'Board is empty: place a few stones first',
    anDraft: 'Drafting… round {r}',
    anDone: 'Move {n} · {ev} · depth {d}',
    anBest: 'Best', anBalance: 'Balance',
    anBalBusy: 'Official balance search…',
    anBalDone: '{n} balanced points: {list}',
    anBalEval: ' (engine verdict for this pick: |eval| ≈ {v}; ≤ 50 is inside the official balance window)',
    anBalOpenHints: [
      'The official opening is only 3 moves (B1 tengen · W2 inside 3x3 · B3 inside 5x5); 3 points is the sensible number to evaluate.',
      'Tengen is the fixed first move and needs no evaluation; only White 2 and Black 3 are actually searched.',
      'Evaluating 4 or more leaves the opening stage, and the eval stops being reliable.',
      '"Even" means |eval| <= 50 (the official balance window); larger is more lopsided - near 200 is clearly one-sided.',
      'Balance points are rule-bound: Renju (forbidden moves) and freestyle give different points; the result only holds for the rule currently selected.',
      'Under Taraguchi-10 (a 5-move opening) you may evaluate up to 5 points.',
    ],
    anBalNoEngine: 'Balance sub-engine unavailable (native balance search did not answer) — returned empty rather than substituting the playing engine for balance points; retry shortly',
    anBalFail: 'Balance search failed: ',
    anBalnSet: 'Balance point count set to {n} (3 fixed on empty board)',
    anBalnHint: 'Balance point count (1 or 2; 3 fixed on an empty board)',
    balStart: 'Balance search started: marks and routes refine as it runs; press Balance again to stop (marks stay)',
    balRunStat: 'Balancing · depth {d} · {t}s',
    balStopShow: 'Stop',
    balRunTip: 'Stop the balance search (marks stay; play a stone of the marked colour to clear each)',
    balTip: 'Continuous balance search; press again to stop (marks stay)',
    balOpenDone: 'Empty board: the 3-move official balanced opening is ready - play the marked colours yourself; each mark clears when matched',
    balKept: ' (stopped: marks kept; a stone of the matching colour clears its own mark, a wrong one keeps it, and the whole layer clears once the stones played since the picks were made reach the point count; undo restores it, undoing past the picks clears it)',
    balAllDone: 'All balance marks matched: cleared (undo restores them)',
    anBalLabel: 'Points',
    anBalColor: ' (Blue = White, Purple = Black)',

    balCall: 'Balance picks',
    balCallT: 'Auto-call picks via the official balance search (YXBALANCE)',
    balCallBusy: 'Official balance search…',
    balCallDone: '{n} official balanced picks called: {list}',
    balCallFail: 'Balance search failed: ',
    balSwapNow: 'Engine says: swap now',
    anBal1Off: 'Official balanced move: {list}',
    anBal2Off: 'Official balanced pair: {list}',
    ofRegion: 'Outside the allowed area for this move',
    taraSwapped: 'Sides swapped',
    taraSwapAi: 'AI swapped sides',
    tagTara: 'Tarannikov swap eval',
    taraYes: 'Swap',
    taraNo: 'Play on',
    anAfter: 'after 2 plies',
    guideYama: 'B1 → W2 → B3', guideYamaEn: 'B1 → W2 → B3',
    guideSwap: 'Waiting for the colour swap', guideSwapEn: 'awaiting swap',
    swapTtl: 'Swap finished · pick first or second',
    swapFirst: 'First · Black', swapSecond: 'Second · White',
    ruleName: {
      0: 'Freestyle', 1: 'Freestyle · overline loses', 2: 'Renju (forbidden)',
      5: 'Swap1', 6: 'Yamaguchi', 7: 'Taraguchi-10', 8: 'Tarannikov',
    },
    ruleHint: {
      0: 'Freestyle: five or more in a row wins.',
      1: 'Standard: overlines do not win - exactly five.',
      2: 'Renju: black is forbidden (3-3 / 4-4 / overline), white is not.',
      5: 'Swap1: after black`s first stone, white may swap colours.',
      6: 'Yamaguchi: black places 3 stones (B1 centre, W2 3x3, B3 5x5) and declares the number of 5th-move picks; white picks a colour and plays the 4th anywhere; black names the picks, white chooses one as the 5th.',
      7: 'Taraguchi-10: B1 centre, W2 within 3x3, B3 5x5, W4 7x7; black plays the 5th (9x9) or calls ten, white picks one, then white picks a colour.',
      8: 'Tarannikov: B1 centre, W2 3x3, B3 5x5, W4 7x7, B5 9x9; after every move the opponent may swap colours. No tentative fifths.',
    },
    ruleKept: 'Rule switched to "{r}": the current board is kept as-is and play continues under the new rule (result and forbidden marks recomputed)',
    fbBlocked: 'Forbidden: Black may not play here (3-3 / 4-4 / overline) - the red crosses on the board are exactly those points',
  },
};
function T(k) { var d = I18N[S.lang] || I18N.zh; return d[k] !== undefined ? d[k] : k; }

// ---- state: S is persisted (gbcalc.settings.v1), G is runtime only ----
var S = {
  lang: 'zh', theme: 'light',
  mode: 'pve',

  egSeq: true, egColor: 1,

  egLocked: false, egBase: null,

  aiB: false, aiW: false,
  side: '',

  turnMs: 2000,
  rule: 0,
  cores: 0, hashMB: 0,
  weights: '',
  candRange: 3, maxDepth: 100, maxNodes: 0,
  variant: '',
  hashDefMig: false,
  coresDefault: '',

  coach: false,

  bgThink: false,
  dynTime: true,

  showNum: true,
  logOn: true,
  codeOn: true,
  coordOn: true,
  anaData: true,

  rvNum: false,
  rvSpeedSec: 1,
  paused: false,

  boardColor: '', pageBgColor: '', cssVars: null,

  customColors: { board: '', page: '' },

  previewOn: true,
  undoMark: true,
  customBase: 'light',
  // Default 1 analysis point: a single-PV search reaches ~2 ply deeper than a 3-PV search
  // at the same 10 s budget (measured 27 vs 25), so full-strength analysis is the default
  // and multi-point routes stay opt-in through the Analysis-points setting.
  nbest: 1,

  cards: null,

  // Font preferences (2026-10-30): { size:'small'|'normal'|'large', ui, log, num, numSize }
  uiFont: null,
};

var G = {
  moves: [],
  board: null,
  busy: false,
  engineOffline: false,
  retryTimer: 0,
  retryLeft: null,

  sideSettle: false,
  sideSettleT: 0,
  sideSettleWasBusy: false,
  reconBoost: false,
  over: false,
  lastStat: null,
  curve: [],
  heat: [],
  heatGen: 0,
  heatColors: 2,

  coach: [],
  coachGen: 0,
  heatLen: -1,
  nums: [],
  think: [],
  missRings: [],
  redo: [],
  rvRecord: null,
  loaded: null,
  review: null,
  rvPlaying: false,
  rvTimer: 0,

  host: { cpu: 4, threadsDefault: 2, threadsMax: 3, memMB: 4096, native: false },
  hover: null,
  animId: 0,

  ana: { gen: 0, busy: false, kind: '', marks: [], rows: [],

         defWinUntil: 0, defRefining: false, autoDefend: false, defTimer: null,

         deferTmr: null },

  fwd: { on: false, gen: 0, line: [], idx: -1, hover: -1, busy: false, timer: 0,
         committed: -1, hold: false, sel: -1, hoverTimer: 0, base: 0, kind: '', atk: 0,

         wantVcx: false, want: '', want2: '', vcxAt: -1, vcxMarks: [] },
};

function newBoard() {
  var m = [], y, x, row;
  for (y = 0; y < N; y++) { row = []; for (x = 0; x < N; x++) row.push(0); m.push(row); }
  return m;
}
function hideReviewNav() {
  els.btn_rv_prev.hidden = els.btn_rv_next.hidden = els.rvPos.hidden = els.btn_rv_exit.hidden = true;

  rvStopPlay();
  if (els.btn_rv_play) els.btn_rv_play.hidden = true;
  if (els.rvSpeed) els.rvSpeed.hidden = true;
}
function setMissBox() {
  var n = G.review ? G.review.miss : 0;
  els.rvMiss.textContent = T('miss') + ' ' + n;
}
function resetGame(keepLoaded) {
  engMsgClear();
  // A new game / empty board must have a clean TT - hot entries from evaluation / analysis / the previous game bias the first move.
  try { LocalAI.markDirty(); } catch (eRG0) {}
  G.moves = []; G.board = newBoard(); G.curve = [];
  clearHeat();
  clearCoach();
  anaReset();
  // Restarting a game must also switch Live Analysis to the new board; the old code let the previous game's live job keep running.
  liveAnaBoardChanged();
  G.ana.autoDefend = false;
  if (els.swapPop) els.swapPop.hidden = true;
  G.missRings = []; G.redo = []; G.review = null; G.lastStat = null;
  G.over = false;

  S.egLocked = false; S.egBase = null;
  if (!keepLoaded) G.loaded = null;
  els.dockL.style.display = '';
  els.dockR.style.display = '';
  hideReviewNav();
  setMissBox();
  persistGame();
  paint();
}
function curColor() { return (G.moves.length % 2 === 0) ? 1 : 2; }

function myColor() { return (!!S.aiB === !!S.aiW) ? 0 : (S.aiB ? 2 : 1); }

function isAiColor(c) { return (c === 1) ? !!S.aiB : !!S.aiW; }

function isUserColor(c) { return !isAiColor(c); }

function aiVsAi() { return !!S.aiB && !!S.aiW; }

function humanBoth() { return !S.aiB && !S.aiW; }

function setAiSides(b, w) {

  if (linkSessionOn() && LINK_CFG_LAST &&
      typeof LINK_CFG_LAST.aiB === 'boolean' && typeof LINK_CFG_LAST.aiW === 'boolean') {
    b = LINK_CFG_LAST.aiB === true; w = LINK_CFG_LAST.aiW === true;
  }
  S.aiB = !!b; S.aiW = !!w;
  S.side = (S.aiB === S.aiW) ? '' : (S.aiB ? 'w' : 'b');
  try { dashEvalRefresh(); } catch (e) {}
  try { bgThinkYield(); } catch (e2) {}
}

var els = {};
function grab() {
  ['t_title','t_ver','btn_history','btn_lang','btn_color','btn_about','about','ab_body','ab_close','t_about',
   'board','boardWrap',
   'btn_pause','btn_prev','btn_next','btn_reset','btn_save','boardBtns',
   'btn_rot','btn_mirror','btn_shift','mirrorPop','shiftPop','t_mirrorTtl','t_shiftTtl',
   'btn_mv_fv','btn_mv_fh','btn_mv_d1','btn_mv_d2','btn_mv_close',
   'btn_mv_up','btn_mv_down','btn_mv_left','btn_mv_right','btn_shift_close',
   'btn_ten','btn_balcall','yamaDecl','taraSwap','btn_tara_yes','btn_tara_no',
   'openBar','openHint','boardFoot','swapPop','t_swapTtl','btn_swap_first','btn_swap_second',
   't_code','inp_code','btn_copy','btn_paste','btn_load',
   'btn_review','rvBar','rvGroup','btn_recite','btn_replay','rvMiss',
   'btn_rv_prev','btn_rv_next','btn_rv_exit','rvPos','btn_redo_rv','btn_save_rv','btn_rv_hist',
   'btn_rv_play','rvSpeed',

   'btn_link', 'linkPane','linkStatus','lk_auto','lk_bal','lk_eval',
   'lk_select','lk_black','lk_white',
   'btn_vis','visPane','visView','visBox','visInput','visImg','visPos','btn_vis_del',
   'btn_vis_prev','btn_vis_next','btn_vis_upload','btn_vis_shot',
   'btn_vis_rec','btn_vis_rc','visRcBox','btn_vis_load','btn_vis_vc','visMsg','file_vis',

   'btn_vis_crop','visCrop','cropStage','cropCanvas','t_visCropTitle','t_visCropHint','t_visCropSize',
   'btn_crop_reset','btn_crop_cancel','btn_crop_ok',

   'btn_vis_edit','visEditBar','btn_ve_swap','btn_ve_del','btn_ve_add','btn_ve_addb',
   'btn_ve_addw','veAddKeys','btn_ve_fillb','btn_ve_fillw','btn_ve_undo',
   'visCodeBar','visCode','btn_vis_codecopy','t_visCode',
   'btn_vd_sel','btn_vd_all','btn_vd_del',
   'visDrawer','vdList','vdCount','btn_vd_close','t_visDrawer','t_vdTip',
   'stage','dockL','dockR','boardCol',
   't_setup','seg_mode','seg_side','t_mode','t_side','t_turn','sideHint',
   'egBar','btn_eg_ok','btn_eg_seq','btn_eg_free','egKeys','btn_eg_b','btn_eg_w',
   'num_turn','t_rule','sel_rule','ruleHint',
   'sysInfo','t_cores','sel_cores','coresHint','t_hash','sel_hash','t_variant','sel_variant','variantHint','t_weights','sel_weights','weightsHint','t_candRange','sel_candRange','candRangeHint','t_multiPv','sel_multiPv','multiPvHint',
   't_maxDepth','sel_maxDepth','inp_maxDepth','t_maxNodes','sel_maxNodes','inp_maxNodes',

   't_secGame','t_secEngine','t_secView','t_secCode',

   'hashInfo',
   't_coach','chk_coach','t_coachHint',
   'heatLegend','t_heatBest','t_heatGood','t_heatFair','t_heatPoor',
   't_showNum','chk_num','t_showNumHint',
   't_showLog','chk_log','t_showLogHint',
   't_showCode','chk_code','t_showCodeHint',
   't_showCoord','chk_coord','t_showCoordHint',
   't_bgThink','btn_bgThink','t_bgThinkHint',
   't_dynTime','btn_dynTime','t_dynTimeHint',
   'btn_rv_num',
   't_preview','chk_preview','t_previewHint',
   't_undoMark','chk_undoMark','t_undoMarkHint',
   'fwdBox','btn_fwd','btn_fwd_vcf','btn_fwd_vct','btn_fwd_ok','btn_fwd_prev','btn_fwd_next','fwdBody','fwdMsg','fwdSeq','fwdLg','fwdLgB','fwdLgW','btn_fwd_clear',
   'vcxPop','vcxPopBody','vcxPop_close','t_vcxPop',
   't_engine','t_depth','t_speed','t_nodes','t_time','t_eval','t_best',
   'st_depth','st_speed','st_nodes','st_time','st_eval','st_best','st_line','pvBox',

  'turnPill',
   't_curve','t_curveTtl','curve','curveAxis','curveScroll','curveWrap','curveHover','curveInfo',
   't_blackCurve','t_whiteCurve','ci_b_score','ci_b_win','ci_w_score','ci_w_win',
   'drawer','drList','drCount','dr_save','dr_open','dr_del','dr_close','dr_all',
   'dr_exp','dr_imp','ctxMenu','file_imp',

   'btn_color','colorPop','t_color','cp_close','cp_target','cp_sv','cp_hue',
   'cp_r','cp_g','cp_b','cp_rn','cp_gn','cp_bn','cp_hex','cp_presets','cp_prev','cp_hint','cp_reset',
   'cpPresetRow','cp_theme_presets',
   'cpThemesView','cpCustomView','cp_custom','cp_custom_back','t_cpCustom',
   't_cpTarget','t_cpHex','t_cpPreset',
   'btn_set','btn_settings','setPop','btn_aiside','btn_nums','aiSidePop','btn_ai_close',
   'ai_side_b','ai_side_w','t_aiTurn','num_turn2','btn_live',
   't_analysis','btn_an_calc','btn_an_bal','btn_an_baln','btn_an_defend',
   'routesBox','rtList',
   'num_nbest','t_nbest','t_nbestHint',
   't_history','t_saved','t_drTip','ab_home'].forEach(function (id) {
    els[id] = document.getElementById(id);
  });
}

// Stones look slightly blurry (user report): the main board is a canvas drawn at resolution = dpr only:
// on 100% / 125% scaled screens dpr is just 1 / 1.25, so a 25px-radius stone has only 25-31 physical pixels;
// anti-aliasing, move numbers and grid lines all look soft. Raise the backing store to at least 2x (supersampling),
// CSS size unchanged - stones, shadows, textures and digits become sharp in one go. Cost is 3x more pixels per redraw,
// but board redraw is only a few dozen arcs + one blit, measured imperceptible.
var BOARD_MIN_DPR = 2;
function boardDpr() { return Math.max(BOARD_MIN_DPR, window.devicePixelRatio || 1); }

function layoutBoard() {
  // Shape the bottom key row first (single line / balanced two lines), then measure the board - otherwise it would measure once against the old height.
  try { layoutFootRows(); } catch (eFL) {}
  var box = els.boardWrap.getBoundingClientRect();

  var pad = 4;
  var side = Math.max(160, Math.min(box.width, box.height) - pad * 2);
  var dpr = boardDpr();
  els.board.style.width = side + 'px';
  els.board.style.height = side + 'px';
  els.board.width = Math.round(side * dpr);
  els.board.height = Math.round(side * dpr);
  paint();
  drawCurve();
}

// ---- Bottom key row ------------------------------------------------------------
// (1) when the window narrows the keys under the board fold evenly into two rows; (2) opening AI side / board shift
// hides the other in-row keys temporarily and expands the pop-up in place without changing the board size:
// - the two rows are not natural flex-wrap (that fills the first line then drops everything else to the second, ugly),
// but force a break at the **most balanced position** with .bf-brk (flex-basis:100%) after measuring width.
// - when breaking, the three outer wrappers are flattened with display:contents so buttons become same-level flex items;
// groups (.bgroup) are not split.
var _footSig = '';
function footIsHidden(el) {
  if (!el) return true;
  if (el.hidden) return true;
  var cs = getComputedStyle(el);
  return cs.display === 'none' || cs.visibility === 'hidden';
}
// Natural width needed for one line: wrapper boxes use 'sum of child widths + gaps', others use their own width
function footNeedWidth(foot) {
  var cs = getComputedStyle(foot);
  var gap = parseFloat(cs.columnGap) || 0;
  var need = 0, n = 0;
  [].forEach.call(foot.children, function (c) {
    if (c.classList.contains('bf-brk') || footIsHidden(c)) return;
    if (c.id === 'boardBtns' || c.classList.contains('bf-l') || c.classList.contains('bf-r')) {
      var g = parseFloat(getComputedStyle(c).columnGap) || 0, w = 0, m = 0;
      [].forEach.call(c.children, function (ch) {
        if (footIsHidden(ch)) return;
        w += ch.getBoundingClientRect().width;
        ++m;
      });
      need += w + g * Math.max(0, m - 1);
    } else {
      need += c.getBoundingClientRect().width;
    }
    ++n;
  });
  return need + gap * Math.max(0, n - 1);
}
function footLeaves(foot) {  var out = [];
  [].forEach.call(foot.children, function (c) {
    if (c.classList.contains('bf-brk') || footIsHidden(c)) return;
    if (c.id === 'boardBtns' || c.classList.contains('bf-l') || c.classList.contains('bf-r')) {
      [].forEach.call(c.children, function (g) {
        if (!footIsHidden(g)) out.push(g);
      });
    } else {
      out.push(c);
    }
  });
  return out;
}
// Opening a pop-up hides other in-row keys, the row gets shorter (29.8 -> 24px) and the board grows 6px, causing flicker.
// Remember the 'natural row height with no pop-up' and lock the row height while a pop-up is open.
var _footBaseH = 0;

function layoutFootRows(force) {
  var foot = document.getElementById('boardFoot');
  if (!foot) return;
  if (!foot.classList.contains('pop-ai') && !foot.classList.contains('pop-shift') &&
      !foot.classList.contains('pop-mirror')) {
    // idle: clear the lock before measuring so a previous lock is not mistaken for the natural height
    foot.style.minHeight = '';
    var h0 = foot.offsetHeight;
    if (h0 > 0) _footBaseH = h0;
  }
  var sig = foot.clientWidth + '|' + foot.className + '|' +
            ['btn_live', 'btn_aiside'].map(function (id) {
              var e = document.getElementById(id);
              return e ? (footIsHidden(e) ? 0 : 1) : 0;
            }).join('');
  if (!force && sig === _footSig) return;
  _footSig = sig;

  var brk = foot.querySelector('.bf-brk');
  if (brk && brk.parentNode) brk.parentNode.removeChild(brk);
  foot.classList.remove('bf-two');

  // If one line fits, stop here (do not change the original look).
  // Cannot measure scrollWidth: with flex-wrap on, content always 'fits' (it wraps itself); with wrap off,
  // items flex-shrink back into the container - neither measures 'really does not fit'.
  // Instead sum 'each wrapper's natural width (children + gaps)' and compare.
  var need = footNeedWidth(foot);
  if (need <= foot.clientWidth + 2) return;

  var items = footLeaves(foot);
  if (items.length < 3) return;
  var widths = items.map(function (e) { return e.getBoundingClientRect().width; });
  var total = widths.reduce(function (a, b) { return a + b; }, 0);
  var acc = 0, best = 0, bestDiff = Infinity;
  for (var k = 1; k < items.length; ++k) {
    acc += widths[k - 1];
    var d = Math.abs(acc - (total - acc));
    if (d < bestDiff) { bestDiff = d; best = k; }
  }
  if (best < 1) return;
  foot.classList.add('bf-two');
  var b = document.createElement('i');
  b.className = 'bf-brk';
  var anchor = items[best];
  anchor.parentNode.insertBefore(b, anchor);
}
// All three pop-ups share one observer: every open/close path goes here (including outside-click close)
var _footObs = null;
function syncFootPops() {
  var foot = document.getElementById('boardFoot');
  if (!foot) return;
  var cls = '';
  ['aiSidePop', 'shiftPop', 'mirrorPop'].forEach(function (id) {
    var el = document.getElementById(id);
    if (cls || !el || el.hidden) return;
    cls = 'pop-' + id.replace('Pop', '').replace('aiSide', 'ai').toLowerCase();
  });
  foot.classList.remove('pop-ai', 'pop-shift', 'pop-mirror');
  if (cls) foot.classList.add(cls);
  // Lock the row height while a pop-up is open: hiding other keys makes the row collapse and the board suddenly grow (flicker)
  foot.style.minHeight = (cls && _footBaseH > 0) ? _footBaseH + 'px' : '';
  // Pop-up height = height of the in-row 'three transform modes' dashed box (.bgroup) = the whole row's natural height;
  // use the exact same pixel value to truly match heights (the rem fallback differs by 0.4px and does not adapt to font size).
  ['aiSidePop', 'shiftPop', 'mirrorPop'].forEach(function (id) {
    var el = document.getElementById(id);
    if (el) el.style.minHeight = (cls && _footBaseH > 0) ? _footBaseH + 'px' : '';
  });
  layoutFootRows(true);
}
function footPopsWatch() {
  if (_footObs || !window.MutationObserver) return;
  _footObs = new MutationObserver(function () { syncFootPops(); });
  ['aiSidePop', 'shiftPop', 'mirrorPop'].forEach(function (id) {
    var el = document.getElementById(id);
    if (el) _footObs.observe(el, { attributes: true, attributeFilter: ['hidden'] });
  });
}

function css(name) {
  return getComputedStyle(document.body).getPropertyValue(name).trim();
}

function geom() {
  var cv = els.board, dpr = boardDpr();
  var size = cv.width / dpr;
  var axis = Math.max(14, size * 0.055);
  var pad = axis + Math.max(4, size * 0.012);
  var gap = (size - pad * 2) / (N - 1);
  return { size: size, dpr: dpr, axis: axis, pad: pad, gap: gap };
}

function numShown() { return (RV_MODE || RVA_MODE) ? !!S.rvNum : !!S.showNum; }

// Display options: move numbers / coordinates / preview box (shared by trainer and review; log and position code always shown)
function applyShowOptions() {
  try { paint(); } catch (eP) {}
}

// Move numbers: serif face (Source Han Serif / Noto Serif SC), centred by glyph box instead of
// the em box - with a serif face the em middle sits visibly high inside the stone.
// 2026-10-30: the face and the three size levels are user settings (Settings -> Font).
var NUM_FONT = '"Source Han Serif SC","Noto Serif SC","Noto Serif CJK SC","思源宋体","SimSun",serif';
var NUM_SCALE = 0.5;              // small .44 / normal .50 / large .58
var NUM_WEIGHT = 700;             // User adjustable: 300 / 400 / 500 / 700 / 900 (5-tier slider on the Settings page)
var NUM_ITALIC = false;
var STONE_STYLE = 'flat';         // flat = flat solid colour; real = realistic (gradient + highlight); jade = jade stone (veins + translucency)
function numFontStr(px, weight) {
  var w = (weight === undefined || weight === null) ? NUM_WEIGHT : weight;
  return (NUM_ITALIC ? 'italic ' : '') + w + ' ' + px + 'px ' + NUM_FONT;
}
function numGlyphDy(ctx, txt) {
  var m = ctx.measureText(txt);
  var a = m.actualBoundingBoxAscent, d = m.actualBoundingBoxDescent;
  return (isFinite(a) && isFinite(d)) ? (a - d) / 2 : 0;
}

function pxy(p) { return p.x !== undefined ? [p.x, p.y] : [p[0], p[1]]; }
function pset(p, x, y) { if (p.x !== undefined) { p.x = x; p.y = y; } else { p[0] = x; p[1] = y; } }

function layoutTip(msg) {
  setStat(null, msg);
  var host = document.getElementById('boardCol');
  if (!host) return;
  var old = document.getElementById('layTip');
  if (old && old.parentNode) old.parentNode.removeChild(old);
  var d = document.createElement('div');
  d.id = 'layTip'; d.className = 'laytip'; d.textContent = msg;
  host.appendChild(d);
  setTimeout(function () { if (d && d.parentNode) d.parentNode.removeChild(d); }, 1800);
}
function layoutAlive() {
  if (RV_MODE || G.review) { layoutTip(T('layoutRV')); return false; }
  if (G.busy) { layoutTip(T('layoutBusy')); return false; }
  return true;
}

function layoutApply(map) {
  if (!layoutAlive()) return false;
  var lists = [G.moves], r, i, p, q;
  // G.redo stores 'an array of one / two moves'; legacy history also allows the {moves:[...]} shape
  if (G.redo) for (r = 0; r < G.redo.length; r++) lists.push(G.redo[r].moves || G.redo[r]);
  if (S.egBase) lists.push(S.egBase);
  if (G.loaded && G.loaded.moves) lists.push(G.loaded.moves);
  for (r = 0; r < lists.length; r++)
    for (i = 0; i < lists[r].length; i++) {
      q = map.apply(null, pxy(lists[r][i]));
      if (q[0] < 0 || q[1] < 0 || q[0] >= N || q[1] >= N) { setStat(null, T('shiftOOB')); return false; }
    }
  for (r = 0; r < lists.length; r++)
    for (i = 0; i < lists[r].length; i++) {
      p = lists[r][i]; q = map.apply(null, pxy(p)); pset(p, q[0], q[1]);
    }
  G.board = newBoard();
  for (i = 0; i < G.moves.length; i++) { p = G.moves[i]; G.board[p.y][p.x] = p.c; }
  G.hover = null;
  clearHeat();
  G.coach = []; G.coachGen++;
  anaReset();
  G.missRings = [];
  if (G.fwd && G.fwd.on && !G.fwd.hold) fwdQueue();
  paint();
  syncCodeUI();
  return true;
}

var ROT_CW  = function (x, y) { return [N - 1 - y, x]; };
var ROT_CCW = function (x, y) { return [y, N - 1 - x]; };
var FLIP_H  = function (x, y) { return [N - 1 - x, y]; };
var FLIP_V  = function (x, y) { return [x, N - 1 - y]; };
var DIAG_1  = function (x, y) { return [y, x]; };
var DIAG_2  = function (x, y) { return [N - 1 - y, N - 1 - x]; };
var SHIFT_U = function (x, y) { return [x, y - 1]; };
var SHIFT_D = function (x, y) { return [x, y + 1]; };
var SHIFT_L = function (x, y) { return [x - 1, y]; };
var SHIFT_R = function (x, y) { return [x + 1, y]; };

function cellAt(px, py) {
  var g = geom();
  var x = Math.round((px - g.pad) / g.gap), y = Math.round((py - g.pad) / g.gap);
  if (x < 0 || y < 0 || x >= N || y >= N) return null;
  return { x: x, y: y };
}

// ---- board rendering: grid, stones, marks, guidance ----
// Stone style: flat = the system's original solid-colour stones; real = realistic (radial gradient + upper-left highlight + thin rim).
// Both the main board and the link board go through here; switching Real / Flat in Settings changes both.
// ---- Jade stone material ---------------------------------------------------------------
// The user wanted 'realistic jade texture with faint veins', so this is not a single gradient but a **baked bitmap**:
// jade body (radial gradient + edge translucency) + 3-5 low-contrast mineral veins (Bezier, one brighter crystal edge) + fine grain +
// a touch of specular highlight. Bake only 6 per game (6 per colour); placing a stone is just drawImage, so paint cost barely changes.
// Six textures cycle by modulo grid index: a given move's texture stays fixed (no flicker) and the board does not show repetition.
var JADE_TEX = { r: -1, dpr: -1, blk: [], wht: [] };
var JADE_SLOTS = 6;
function jadeRand(seed) {
  var t = seed >>> 0;
  return function () {
    t = (t + 0x6D2B79F5) >>> 0;
    var x = t;
    x = Math.imul(x ^ (x >>> 15), x | 1);
    x ^= x + Math.imul(x ^ (x >>> 7), x | 61);
    return ((x ^ (x >>> 14)) >>> 0) / 4294967296;
  };
}
function jadeTexBuild(r, dpr, c, seed) {
  var rr = Math.max(4, r * dpr);
  var side = Math.ceil(rr * 2) + 2;
  var cv = document.createElement('canvas');
  cv.width = side; cv.height = side;
  var z = cv.getContext('2d');
  var cx = side / 2, cy = side / 2;
  z.save();
  z.beginPath(); z.arc(cx, cy, rr, 0, Math.PI * 2); z.clip();
  // Jade body: slightly brighter centre (translucency), darker rim but a thin highlight ring left - the 'oily' look comes from that ring
  var g = z.createRadialGradient(cx - rr * 0.32, cy - rr * 0.38, rr * 0.04, cx, cy, rr * 1.04);
  if (c === 1) {            // Dark jade
    g.addColorStop(0.00, '#3d4643');
    g.addColorStop(0.14, '#2a312e');
    g.addColorStop(0.48, '#171c1a');
    g.addColorStop(0.84, '#0c100f');
    g.addColorStop(1.00, '#050706');
  } else {                  // White jade (mutton-fat)
    g.addColorStop(0.00, '#fefcf6');
    g.addColorStop(0.26, '#f8f4e7');
    g.addColorStop(0.58, '#ece5d3');
    g.addColorStop(0.84, '#d8d0b8');
    g.addColorStop(1.00, '#c0b79c');
  }
  z.fillStyle = g; z.fillRect(0, 0, side, side);

  var rnd = jadeRand(seed);
  // Cottony structure: first lay a few very faint cloudy wisps (jade's 'cotton'), more natural than lines
  var clouds = 2 + Math.floor(rnd() * 3);
  for (var w = 0; w < clouds; w++) {
    var wx = cx + (rnd() - 0.5) * rr * 1.3, wy = cy + (rnd() - 0.5) * rr * 1.3;
    var wr = rr * (0.22 + rnd() * 0.45);
    var cg = z.createRadialGradient(wx, wy, 0, wx, wy, wr);
    var ca = c === 1 ? (0.055 + rnd() * 0.055) : (0.100 + rnd() * 0.075);
    cg.addColorStop(0, (c === 1 ? 'rgba(206,222,212,' : 'rgba(232,224,200,') + ca.toFixed(3) + ')');
    cg.addColorStop(1, 'rgba(255,255,255,0)');
    z.fillStyle = cg; z.fillRect(0, 0, side, side);
  }
  // Layered pale variegation (from the user's stone reference image): jade's internal layering is 'thick, soft-edged pale bands',
  // not white lines drawn on a sphere. Method: several near-parallel, gently undulating bands, half bright / half dark, blurred by ~1px,
  // reading as layers inside the stone rather than lines on its surface. Layers stay inside the sphere (already clipped), never spill past the rim.
  var layers = 4 + Math.floor(rnd() * 3);
  for (var li = 0; li < layers; li++) {
    var ly = cy + (rnd() - 0.5) * rr * 1.15;
    var amp = rr * (0.02 + rnd() * 0.07) * (rnd() < 0.5 ? 1 : -1);
    var thick = rr * (0.09 + rnd() * 0.15);
    var tilt = (rnd() - 0.5) * 0.5;
    var light = rnd() < 0.55;
    // White jade must 'show layers', dark jade stays cleanly near-black (stones in the reference are almost pure black)
    var la = (c === 1)
      ? (light ? (0.020 + rnd() * 0.020) : (0.028 + rnd() * 0.024))
      : (light ? (0.070 + rnd() * 0.055) : (0.300 + rnd() * 0.100));
    z.save();
    z.filter = 'blur(' + Math.max(0.8, rr * 0.075).toFixed(2) + 'px)';
    z.beginPath();
    z.moveTo(cx - rr * 1.35, ly);
    z.bezierCurveTo(cx - rr * 0.45, ly - amp, cx + rr * 0.45, ly + amp, cx + rr * 1.35, ly + tilt * rr);
    z.lineTo(cx + rr * 1.35, ly + tilt * rr + thick);
    z.bezierCurveTo(cx + rr * 0.45, ly + amp + thick, cx - rr * 0.45, ly - amp + thick, cx - rr * 1.35, ly + thick);
    z.closePath();
    z.fillStyle = (c === 1)
      ? (light ? 'rgba(126,144,134,' + la.toFixed(3) + ')' : 'rgba(0,0,0,' + (la * 1.2).toFixed(3) + ')')
      : (light ? 'rgba(255,255,252,' + la.toFixed(3) + ')' : 'rgba(188,180,156,' + la.toFixed(3) + ')');
    z.fill();
    z.restore();
  }

  var dots = Math.round(rr * rr * 0.12);
  for (var i = 0; i < dots; i++) {
    var ang = rnd() * Math.PI * 2, rad = Math.sqrt(rnd()) * rr;
    z.fillStyle = (rnd() < 0.5)
      ? 'rgba(255,255,255,' + (0.010 + rnd() * 0.028).toFixed(3) + ')'
      : 'rgba(0,0,0,' + (0.008 + rnd() * 0.020).toFixed(3) + ')';
    z.fillRect(cx + Math.cos(ang) * rad, cy + Math.sin(ang) * rad, 1, 1);
  }
  // Jade should have a glassy sheen like water glass (user request): the optical signature of a glass bead is four stacked layers,
  // (1) a soft large elliptical highlight (2) a sharp small specular (3) a Fresnel bright rim (brighter toward the edge)
  // (4) a touch of light bounced up from the board at the bottom. Only all four give 'water content'; a gradient alone looks plastic.
  // (1) Large highlight (ellipse, upper-left)
  z.save();
  z.translate(cx - rr * 0.26, cy - rr * 0.40);
  z.scale(1, 0.82);
  var bigHl = z.createRadialGradient(0, 0, 0, 0, 0, rr * 0.74);
  bigHl.addColorStop(0.00, (c === 1) ? 'rgba(255,255,255,.30)' : 'rgba(255,255,255,.92)');
  bigHl.addColorStop(0.24, (c === 1) ? 'rgba(255,255,255,.16)' : 'rgba(255,255,255,.55)');
  bigHl.addColorStop(0.55, (c === 1) ? 'rgba(255,255,255,.05)' : 'rgba(255,255,255,.16)');
  bigHl.addColorStop(1.00, 'rgba(255,255,255,0)');
  z.fillStyle = bigHl;
  z.beginPath(); z.arc(0, 0, rr * 0.74, 0, Math.PI * 2); z.fill();
  z.restore();
  // (2) Small specular (sharp, the bead's 'eye')
  var spx = cx - rr * 0.33, spy = cy - rr * 0.39;
  var sp = z.createRadialGradient(spx, spy, 0, spx, spy, rr * 0.145);
  sp.addColorStop(0.00, (c === 1) ? 'rgba(255,255,255,.26)' : 'rgba(255,255,255,.95)');
  sp.addColorStop(0.55, (c === 1) ? 'rgba(255,255,255,.06)' : 'rgba(255,255,255,.22)');
  sp.addColorStop(1.00, 'rgba(255,255,255,0)');
  z.fillStyle = sp;
  z.beginPath(); z.arc(spx, spy, rr * 0.145, 0, Math.PI * 2); z.fill();
  // (3) Fresnel rim: transparent inner -> bright at the edge (a glass edge refracts brightest)
  var fr = z.createRadialGradient(cx, cy, rr * 0.80, cx, cy, rr * 1.0);
  fr.addColorStop(0.00, 'rgba(255,255,255,0)');
  fr.addColorStop(0.55, (c === 1) ? 'rgba(190,214,206,.06)' : 'rgba(255,255,255,.22)');
  fr.addColorStop(0.92, (c === 1) ? 'rgba(206,230,222,.22)' : 'rgba(255,255,255,.60)');
  fr.addColorStop(1.00, (c === 1) ? 'rgba(206,230,222,.30)' : 'rgba(255,255,255,.72)');
  z.fillStyle = fr; z.fillRect(0, 0, side, side);
  // (3b) Lower-right vignette: a white stone's base is bright, highlights alone cannot make a sphere - darken the lower-right slightly so light/dark separate and it reads 3D
  if (c !== 1) {
    var dk = z.createRadialGradient(cx + rr * 0.20, cy + rr * 0.26, rr * 0.30, cx + rr * 0.20, cy + rr * 0.26, rr * 1.02);
    dk.addColorStop(0.00, 'rgba(150,140,116,0)');
    dk.addColorStop(0.72, 'rgba(150,140,116,.06)');
    dk.addColorStop(1.00, 'rgba(132,122,98,.16)');
    z.fillStyle = dk; z.fillRect(0, 0, side, side);
  }
  // (4) Bottom bounce light (the board throws light back onto the stone's base)
  var rl = z.createRadialGradient(cx + rr * 0.06, cy + rr * 0.60, 0, cx + rr * 0.06, cy + rr * 0.60, rr * 0.62);
  rl.addColorStop(0.00, (c === 1) ? 'rgba(120,150,140,.10)' : 'rgba(255,255,255,.34)');
  rl.addColorStop(1.00, 'rgba(255,255,255,0)');
  z.fillStyle = rl; z.fillRect(0, 0, side, side);
  z.restore();
  return cv;
}
function jadeTexPair(r, dpr) {
  if (JADE_TEX.r === r && JADE_TEX.dpr === dpr && JADE_TEX.blk.length) return JADE_TEX;
  JADE_TEX = { r: r, dpr: dpr, blk: [], wht: [] };
  for (var i = 0; i < JADE_SLOTS; i++) {
    JADE_TEX.blk.push(jadeTexBuild(r, dpr, 1, (0x9E3779B9 ^ Math.imul(i + 1, 2654435761)) >>> 0));
    JADE_TEX.wht.push(jadeTexBuild(r, dpr, 2, (0x85EBCA6B ^ Math.imul(i + 1, 2246822519)) >>> 0));
  }
  return JADE_TEX;
}

// Stone contact shadow: bake a radial-gradient dark spot, drawImage when placing. The old ctx.shadowBlur composited a shadow for 40 stones
// every frame at 5.9ms/frame measured (more expensive after supersampling); with a bitmap 40 stones take under 1ms.
var STONE_SHADOW = { r: -1, dpr: -1, cv: null };
function stoneShadowTex(r, dpr) {
  if (STONE_SHADOW.r === r && STONE_SHADOW.dpr === dpr) return STONE_SHADOW.cv;
  var rr = Math.max(4, r * dpr);
  var side = Math.ceil(rr * 2.5);
  var cv = document.createElement('canvas');
  cv.width = side; cv.height = side;
  var z = cv.getContext('2d');
  var mid = side / 2;
  var g = z.createRadialGradient(mid, mid, rr * 0.80, mid, mid, rr * 1.16);
  g.addColorStop(0, 'rgba(0,0,0,.20)');
  g.addColorStop(0.55, 'rgba(0,0,0,.085)');
  g.addColorStop(1, 'rgba(0,0,0,0)');
  z.fillStyle = g;
  z.beginPath(); z.arc(mid, mid, rr * 1.16, 0, Math.PI * 2); z.fill();
  STONE_SHADOW = { r: r, dpr: dpr, cv: cv };
  return cv;
}

function stoneDraw(ctx, px, py, r, c, lw, blkFill, blkEdge, whtFill, whtEdge) {
  if (STONE_STYLE !== 'flat') {
    var dprS = 1;
    try { dprS = ctx.getTransform().a || 1; } catch (eSS) {}
    var sh = stoneShadowTex(r, dprS);
    var shSide = sh.width / dprS;
    // 2026-10-31 (user): nudge the contact shadow to the lower-right, matching the upper-left key light
    ctx.drawImage(sh, px - shSide / 2 + r * 0.11, py - shSide / 2 + r * 0.19, shSide, shSide);
  }
  ctx.beginPath();
  ctx.arc(px, py, r, 0, Math.PI * 2);
  if (STONE_STYLE === 'jade') {
    var dpr = 1;
    try { dpr = ctx.getTransform().a || 1; } catch (eJD) {}
    var pair = jadeTexPair(r, dpr);
    var tex = (c === 1 ? pair.blk : pair.wht)[(((px | 0) * 7 + (py | 0) * 13) % JADE_SLOTS + JADE_SLOTS) % JADE_SLOTS];
    var rr = Math.max(4, r * dpr);
    var sSide = (Math.ceil(rr * 2) + 2) / dpr;   // Blit the bitmap 1:1 at device pixels, no smoothing
    ctx.save();
    ctx.globalAlpha = 0.95;                      // Semi-transparent: the board colour shows through slightly, so it looks like jade
    ctx.drawImage(tex, px - sSide / 2, py - sSide / 2, sSide, sSide);
    ctx.restore();
    // Stone rim: an extremely thin dark edge 'cuts' the stone from the background (jade has no hard highlight rim)
    ctx.beginPath();
    ctx.arc(px, py, r - lw * 0.5, 0, Math.PI * 2);
    ctx.strokeStyle = (c === 1) ? 'rgba(210,226,214,.10)' : 'rgba(96,88,68,.34)';
    ctx.lineWidth = lw;
    ctx.stroke();
    return;
  }
  if (STONE_STYLE === 'real') {
    // Realistic stones should use the sheen from the Font page preview (user request):
    // the preview is CSS `radial-gradient(circle at 32% 28%, ...)`: centre = (-0.36r, -0.44r),
    // default farthest-corner radius = 1.9807r. Use the same colour stops on the board plus a soft white inner top highlight,
    // no longer drawing the old abrupt little white dot.
    var gx = px - r * 0.36, gy = py - r * 0.44;
    var g = ctx.createRadialGradient(gx, gy, 0, gx, gy, r * 1.9807);
    if (c === 1) {
      g.addColorStop(0, '#726d67');
      g.addColorStop(0.28, '#4a4540');
      g.addColorStop(0.68, '#241f1b');
      g.addColorStop(1, '#080706');
    } else {
      g.addColorStop(0, '#ffffff');
      g.addColorStop(0.42, '#f8f3e7');
      g.addColorStop(0.80, '#e0d9c7');
      g.addColorStop(1, '#b8b1a0');
    }
    ctx.fillStyle = g;
    ctx.fill();
    // Matches CSS `inset 0 .08rem .18rem rgba(255,255,255,...)`: a fading white glow around the top rim
    ctx.save();
    ctx.beginPath();
    ctx.arc(px, py, Math.max(1, r - lw * 0.5), Math.PI, Math.PI * 2);
    ctx.closePath();
    ctx.clip();
    var hg = ctx.createLinearGradient(px, py - r, px, py - r * 0.72);
    hg.addColorStop(0, (c === 1) ? 'rgba(255,255,255,.16)' : 'rgba(255,255,255,.55)');
    hg.addColorStop(1, 'rgba(255,255,255,0)');
    ctx.fillStyle = hg;
    ctx.fillRect(px - r, py - r, r * 2, r * 0.3);
    ctx.restore();
    ctx.beginPath();
    ctx.arc(px, py, r, 0, Math.PI * 2);
    ctx.strokeStyle = (c === 1) ? 'rgba(255,255,255,.16)' : 'rgba(120,112,98,.55)';
    ctx.lineWidth = lw;
    ctx.stroke();
    return;
  }
  ctx.fillStyle = (c === 1) ? blkFill : whtFill;
  ctx.fill();
  ctx.strokeStyle = (c === 1) ? blkEdge : whtEdge;
  ctx.lineWidth = lw;
  ctx.stroke();
}
// Move numbers on stones: first draw at the font size, measure actual text width; scale down proportionally if it exceeds the stone's inner width.
// Three-digit move numbers (101, 102...) used to punch through the stone edge; now they shrink to fit.
function fitStoneNum(ctx, txt, px, r, weight) {
  var fpx = Math.max(1, +px || 1);
  ctx.font = numFontStr(fpx, weight);
  var maxW = Math.max(6, r * 1.62);
  var tw = ctx.measureText(txt).width;
  if (tw > maxW && tw > 0) {
    fpx = Math.max(6, fpx * (maxW / tw));
    ctx.font = numFontStr(fpx, weight);
  }
  return fpx;
}
function paint() {
  var cv = els.board, ctx = cv.getContext('2d');
  var g = geom(), dpr = g.dpr, size = g.size, pad = g.pad, gap = g.gap;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);

  ctx.fillStyle = css('--board');
  ctx.fillRect(0, 0, size, size);

  // Grid: ~1.2 CSS px, snapped to whole device pixels so every line stays crisp on any DPI
  // (2x screen = 2 device px = 1 CSS px; 1x = 1 device px, still crisp and thin).
  var lwDev = Math.max(1, Math.round(1.2 * dpr));
  var even = function (v) { return Math.round(v * dpr) / dpr; };
  var odd = function (v) { return (Math.round(v * dpr) + (lwDev % 2 ? 0.5 : 0)) / dpr; };
  var x0 = even(pad), x1 = even(pad + gap * (N - 1));
  ctx.strokeStyle = css('--line');
  ctx.lineWidth = lwDev / dpr;
  ctx.beginPath();
  for (var i = 0; i < N; i++) {
    var p = odd(pad + i * gap);
    ctx.moveTo(x0, p); ctx.lineTo(x1, p);
    ctx.moveTo(p, x0); ctx.lineTo(p, x1);
  }
  ctx.stroke();

  // Board frame: the outer boundary is drawn twice as thick as the inner grid lines.
  ctx.save();
  ctx.lineWidth = (lwDev * 2) / dpr;
  ctx.strokeRect(x0, x0, x1 - x0, x1 - x0);
  ctx.restore();

  ctx.fillStyle = css('--axis');
  var coordPx = Math.max(10, Math.round(g.axis * 0.52 * dpr));
  ctx.font = '400 ' + (coordPx / dpr) + 'px "Segoe UI",system-ui,-apple-system,sans-serif';
  ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic';
  var aMid = g.axis * 0.5, aBase = even(size - aMid);
  // Display option: board coordinates on/off (default on)
  var coordsOn = (typeof S !== 'undefined') ? (S.coordOn !== false) : true;
  if (RVA_MODE && typeof RVA !== 'undefined' && RVA.coordOn === false) coordsOn = false;
  for (i = 0; coordsOn && i < N; i++) {
    var cx = even(pad + i * gap);
    var letter = String.fromCharCode(65 + i);
    var num = String(N - i);
    var ml = ctx.measureText(letter);
    var dyL = (ml.actualBoundingBoxAscent - ml.actualBoundingBoxDescent) / 2;
    ctx.fillText(letter, cx, even(aMid) + dyL);
    ctx.fillText(letter, cx, aBase + dyL);
    var mn = ctx.measureText(num);
    var dyN = (mn.actualBoundingBoxAscent - mn.actualBoundingBoxDescent) / 2;
    ctx.fillText(num, even(aMid), even(pad + i * gap) + dyN);
    ctx.fillText(num, even(size - aMid), even(pad + i * gap) + dyN);
  }

  ctx.fillStyle = css('--star');
  [[3, 3], [11, 3], [7, 7], [3, 11], [11, 11]].forEach(function (s) {
    ctx.beginPath();
    ctx.arc(pad + s[0] * gap, pad + s[1] * gap, Math.max(1.6, gap * 0.09), 0, Math.PI * 2);
    ctx.fill();
  });

  var HEAT4 = HEAT_PAL[2];
  G.coach.forEach(function (h) {
    ctx.fillStyle = HEAT4[Math.max(0, Math.min(3, h.tier - 1))];
    var s = gap * 0.86;
    ctx.fillRect(pad + h.x * gap - s / 2, pad + h.y * gap - s / 2, s, s);
  });

  if (els.heatLegend) {
    var lgN = S.coach ? 4 : 0;
    if (lgN && els.heatLegend.getAttribute('data-colors') !== String(lgN))
      els.heatLegend.setAttribute('data-colors', String(lgN));
  }

  if (G.hover && S.previewOn !== false) {
    var hsz = gap * 0.92, hr = Math.max(2.5, gap * 0.16);
    var hx = pad + G.hover.x * gap - hsz / 2, hy = pad + G.hover.y * gap - hsz / 2;
    ctx.beginPath();
    ctx.moveTo(hx + hr, hy);
    ctx.lineTo(hx + hsz - hr, hy);
    ctx.quadraticCurveTo(hx + hsz, hy, hx + hsz, hy + hr);
    ctx.lineTo(hx + hsz, hy + hsz - hr);
    ctx.quadraticCurveTo(hx + hsz, hy + hsz, hx + hsz - hr, hy + hsz);
    ctx.lineTo(hx + hr, hy + hsz);
    ctx.quadraticCurveTo(hx, hy + hsz, hx, hy + hsz - hr);
    ctx.lineTo(hx, hy + hr);
    ctx.quadraticCurveTo(hx, hy, hx + hr, hy);
    ctx.closePath();

    var hPurple = !!(VIS && VIS.edit);

    var hForbid = (!VIS && !RV_MODE && renjuRule() && forbiddenAt(G.hover.x, G.hover.y));
    ctx.fillStyle = hPurple ? 'rgba(186,152,255,.28)'
      : (hForbid ? 'rgba(226,59,46,.26)' : 'rgba(150,168,196,.20)');
    ctx.fill();
    ctx.strokeStyle = hPurple ? 'rgba(158,120,246,.80)'
      : (hForbid ? 'rgba(226,59,46,.88)' : 'rgba(150,168,196,.66)');
    ctx.lineWidth = Math.max(1.4, gap * 0.055);
    ctx.stroke();
  }

  var r = gap * 0.47;

  if (typeof VIS !== 'undefined' && VIS.edit) {
    (VIS.ghosts || []).forEach(function (gp) {
      var px = pad + gp.x * gap, py = pad + gp.y * gap;
      ctx.save();
      ctx.globalAlpha = 0.45;
      stoneDraw(ctx, px, py, r, gp.c, Math.max(0.68, gap * 0.0195),
                css('--blk'), css('--blk-edge'), css('--wht'), css('--blk'));
      ctx.restore();
    });
    if (VIS.ghosts && VIS.ghosts.length === 2) {
      var gx = [VIS.ghosts[0].x, VIS.ghosts[1].x], gy = [VIS.ghosts[0].y, VIS.ghosts[1].y];
      var bx0 = pad + Math.min.apply(null, gx) * gap - r - gap * 0.10;
      var by0 = pad + Math.min.apply(null, gy) * gap - r - gap * 0.10;
      var bx1 = pad + Math.max.apply(null, gx) * gap + r + gap * 0.10;
      var by1 = pad + Math.max.apply(null, gy) * gap + r + gap * 0.10;
      ctx.save();
      ctx.setLineDash([Math.max(4, gap * 0.16), Math.max(3, gap * 0.10)]);
      ctx.strokeStyle = '#b58cff';
      ctx.lineWidth = Math.max(1.6, gap * 0.06);
      ctx.strokeRect(bx0, by0, bx1 - bx0, by1 - by0);
      ctx.restore();
    }
    if (VIS.swapSel) {
      ctx.save();
      ctx.strokeStyle = '#f0a63c';
      ctx.lineWidth = Math.max(2, gap * 0.08);
      ctx.beginPath();
      ctx.arc(pad + VIS.swapSel.x * gap, pad + VIS.swapSel.y * gap, r * 1.18, 0, Math.PI * 2);
      ctx.stroke();
      ctx.restore();
    }
  }

  var wl = findWinLine(G.board, ruleForRender());
  if (wl) {
    var w0 = wl.cells[0], w1 = wl.cells[wl.cells.length - 1];
    ctx.save();
    ctx.globalAlpha = 0.68;
    ctx.lineCap = 'round';
    ctx.strokeStyle = css('--winline');
    ctx.lineWidth = Math.max(2, gap * 0.07);
    ctx.beginPath();
    ctx.moveTo(pad + w0.x * gap, pad + w0.y * gap);
    ctx.lineTo(pad + w1.x * gap, pad + w1.y * gap);
    ctx.stroke();
    ctx.restore();
  }

  drawForbiddenMarks(ctx, g);

  if ((G.heat.length || G.coach.length) && S.mode !== 'place' && S.mode !== 'endgame' && aiDecorOn()) {
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';

    ctx.font = '500 ' + Math.max(8, gap * 0.26) + 'px "Segoe UI",system-ui,sans-serif';
    ctx.lineJoin = 'round';
    var drawHeatNum = function (h) {
      if (!h.ev) return;
      var px = pad + h.x * gap, py = pad + h.y * gap;
      ctx.lineWidth = Math.max(2.4, gap * 0.1);
      ctx.strokeStyle = 'rgba(255,255,255,.9)';
      ctx.strokeText(h.ev, px, py);
      ctx.fillStyle = '#241f1a';
      ctx.fillText(h.ev, px, py);
    };
    G.coach.forEach(drawHeatNum);
    G.heat.forEach(drawHeatNum);
  }

  if (G.busy && G.think.length && aiDecorOn()) {
    var t = (Date.now() % 1200) / 1200;
    ctx.strokeStyle = '#7a5af8';
    ctx.lineWidth = Math.max(1.6, gap * 0.07);
    G.think.forEach(function (p, i) {
      var a = 0.25 + 0.6 * (0.5 + 0.5 * Math.sin((t + i / G.think.length) * Math.PI * 2));
      ctx.globalAlpha = a;
      ctx.beginPath();
      ctx.arc(pad + p.x * gap, pad + p.y * gap, gap * 0.3, 0, Math.PI * 2);
      ctx.stroke();
    });
    ctx.globalAlpha = 1;
  }

  if (openActive() && aiDecorOn() && OPEN.kind === 'tar' && OPEN.tar && OPEN.tar.called.length) {
    ctx.strokeStyle = '#00bfa5';
    ctx.lineWidth = Math.max(1.6, gap * 0.06);
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
    ctx.font = '600 ' + Math.max(8, gap * 0.3) + 'px "Segoe UI",system-ui,sans-serif';
    OPEN.tar.called.forEach(function (p, i) {
      var px = pad + p[0] * gap, py = pad + p[1] * gap;
      ctx.beginPath(); ctx.arc(px, py, r * 0.62, 0, Math.PI * 2); ctx.stroke();
      ctx.fillStyle = '#00bfa5';
      ctx.fillText(String(i + 1), px, py);
    });
  }

  G.missRings.forEach(function (p) {
    ctx.strokeStyle = css('--miss');
    ctx.lineWidth = Math.max(2, gap * 0.09);
    ctx.beginPath();
    ctx.arc(pad + p.x * gap, pad + p.y * gap, r * 1.25, 0, Math.PI * 2);
    ctx.stroke();
  });

  if (openActive() && aiDecorOn()) drawOpenGuide(ctx, g, r);

  var balHide = false;
  /* 'bal' marks are filtered one by one below: a wrong-colour stone keeps its mark (the stone
     covers it), and the layer closes once the stones played since the picks were made reach the
     number of balance points. Both rules are derived from the move list, so undo brings marks back
     (undoing past the position where the picks were generated clears them for good). */
  if (G.ana.kind === 'bal' && G.ana.marks.length) {
    var balBase = (G.ana.balBase != null) ? G.ana.balBase : 0;
    var balNew = G.moves.length - balBase;
    if (balNew < 0 || balNew >= G.ana.marks.length) balHide = true;
  } else if (G.ana.kind === 'bal1' && G.ana.marks.length) {
    var isStage2 = G.ana.marks.some(function (mk) { return String(mk.badge) === '4'; });
    if (G.moves.length >= (isStage2 ? 5 : 3)) balHide = true;
  }
  /* Layer 1 (lowest): scan squares - all later analysis marks, route preview stones and real stones must cover this */
  if (aiDecorOn() && G.ana.defCells && G.ana.defCells.length)
    drawDefendMarks(ctx, G.ana.defCells, pad, gap);
  /* Layer 2: ordinary analysis circles / balance points / live candidate list */
  if (aiDecorOn()) {
    var lm = G.ana.marks.filter(function (m) { return m && m.live; });
    if (lm.length) drawLiveMarks(ctx, lm, pad, gap);
  }
  if (G.ana.marks.length && (aiDecorOn() || G.ana.kind === 'bal' || G.ana.kind === 'bal1') && !balHide) {

    var mrBase = Math.max(6, gap * 0.40);
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
    var taken = [];
    // One mark per balance point: drop only the ones whose own colour already sits on them,
    // the rest stay until their move is played too.
    var balDraw = G.ana.marks.filter(function (m) { return !m.live; });
    if (G.ana.kind === 'bal')
      balDraw = balDraw.filter(function (m) { return !balMarkMatched(m); });
    function hits(a, b) {
      return !(a.x2 < b.x1 || b.x2 < a.x1 || a.y2 < b.y1 || b.y2 < a.y1);
    }
    balDraw.forEach(function (mk) {
      if (mk.plain) return;
      /* Guard: marks without a tier are treated as tier 0, so ANA_PAL[NaN] cannot break the whole draw */
      if (typeof mk.tier !== 'number') mk.tier = 0;
      /* balance picks get a slightly larger ring so three lines fit inside */
      /* Balance ring = the stone's outer diameter (stone r = gap*0.47), looking like 'a stone with numbers' */
      var mr = (mk.tier < 0) ? gap * 0.47 : mrBase;
      var px = pad + mk.x * gap, py = pad + mk.y * gap;

      var pal = (mk.tier < 0) ? ANA_BAL : ANA_PAL[Math.max(0, Math.min(ANA_PAL.length - 1, mk.tier))];
      if (mk.col) pal = { badge: mk.col, ring: 'rgba(255,255,255,.94)' };

      var mt = mk.inline ? anaInlineMetrics(ctx, mk, mr) : null;
      var multi = mt ? mt.multi : (String(mk.badge).length > 1);
      var pw = mt ? mt.pw : mr * 2, ph = mt ? mt.ph : mr * 2;
      if (!mt && multi) {

        ctx.font = '700 ' + Math.max(8, mr * 0.9) + 'px "Segoe UI",system-ui,sans-serif';
        pw = ctx.measureText(mk.badge).width + mr * 0.9;
        ph = mr * 1.6;
      }
      ctx.beginPath();
      if (multi) {
        if (ctx.roundRect) ctx.roundRect(px - pw / 2, py - ph / 2, pw, ph, ph / 2);
        else ctx.rect(px - pw / 2, py - ph / 2, pw, ph);
      } else {
        ctx.arc(px, py, mr, 0, Math.PI * 2);
      }
      if (mk.tier < 0 && mk.inline) {
        /* Balance: translucent fill + thin solid ring. Violet for Black, sky blue for White; ring holds win rate / score / rank. No more dashed lines (dashes are busy and hard to read on a wooden board), and no opaque white fill covering the stone. */
        var isW = !!mk.col;
        ctx.fillStyle = isW ? 'rgba(86,182,240,.28)' : 'rgba(148,118,246,.28)';
        ctx.fill();
        ctx.lineWidth = Math.max(1.2, gap * 0.030);
        ctx.strokeStyle = isW ? 'rgba(44,158,224,.95)' : 'rgba(126,92,246,.95)';
        ctx.stroke();
      } else {
        ctx.fillStyle = pal.badge; ctx.fill();
        ctx.lineWidth = Math.max(1.6, gap * 0.07);
        ctx.strokeStyle = pal.ring; ctx.stroke();
      }
      taken.push({ x1: px - pw / 2 - 1, y1: py - ph / 2 - 1, x2: px + pw / 2 + 1, y2: py + ph / 2 + 1 });
    });
    balDraw.forEach(function (mk) {
      var px = pad + mk.x * gap, py = pad + mk.y * gap;
      var mr = (mk.tier < 0) ? gap * 0.47 : mrBase;
      if (mk.plain) {

        var pf = Math.max(7, gap * 0.24);
        ctx.font = '600 ' + pf + 'px "Segoe UI",system-ui,sans-serif';
        var palP = (mk.tier < 0) ? ANA_BAL : ANA_PAL[Math.max(0, Math.min(ANA_PAL.length - 1, mk.tier))];
        if (mk.col) palP = { badge: mk.col };
        ctx.lineWidth = Math.max(2, gap * 0.09);
        ctx.strokeStyle = 'rgba(255,255,255,.9)';
        ctx.strokeText(mk.label, px, py);
        ctx.fillStyle = palP.badge;
        ctx.fillText(mk.label, px, py);
        return;
      }

      if (mk.inline) {
        var mt = anaInlineMetrics(ctx, mk, mr);
        if (mk.label || mk.sub) {
          /* Balance (same layout as our web calculator): ring's upper half = win rate, lower half = score, rank becomes a small badge at upper-left instead of competing with the two numbers for the centre. 2026-11-05 (user): old version shared a small mr*0.44 font for both lines, leaving only a tiny '50%' in the ring; now win rate is enlarged independently (fills the upper semicircle first), score second, both auto-shrink by the chord width at their height so any window size / 4-digit score stays inside the ring. */
          var palT = { badge: mk.col || ANA_BAL.badge };
          var FS_FAM = '"Segoe UI",system-ui,sans-serif';
          var wOf = function (fs, txt) {
            if (!txt) return 0;
            ctx.font = '700 ' + fs + 'px ' + FS_FAM;
            return ctx.measureText(String(txt)).width;
          };
          // A circle's usable chord at y=+/-0.28r / +/-0.37r is about 1.92r / 1.86r; use 1.50r as outer safety line,
          // then add the chord shrink from glyph height, so even the longest combination stays inside the ring.
          var capW = mr * 1.50;
          var gapV = mr * 0.10;
          var fsTop = Math.max(9, mr * 0.82);
          var fsBot = Math.max(8, mr * 0.62);
          while (fsTop > 8 && (wOf(fsTop, mk.label) > capW ||
                (fsTop + gapV + fsBot) > mr * 1.70)) {
            fsTop -= 0.4;
            fsBot = Math.max(8, fsTop * 0.72);
          }
          while (fsBot > 6 && wOf(fsBot, mk.sub) > capW) fsBot -= 0.3;
          /* Dark text + white stroke: readable on translucent violet / blue fills and on a dark board (same technique as the scan rings) */
          ctx.strokeStyle = 'rgba(255,255,255,.82)';
          ctx.fillStyle = '#1d2430';
          /* canvas textBaseline is already 'middle' (set at this function's entry), so use centre offsets directly for upper / lower half - do not stack an ascent compensation. */
          if (mk.label) {
            ctx.font = '700 ' + fsTop + 'px ' + FS_FAM;
            ctx.lineWidth = Math.max(1.4, fsTop * 0.20);
            var yTop = py - mr * 0.28;
            ctx.strokeText(mk.label, px, yTop); ctx.fillText(mk.label, px, yTop);
          }
          if (mk.sub) {
            ctx.font = '700 ' + fsBot + 'px ' + FS_FAM;
            ctx.lineWidth = Math.max(1.3, fsBot * 0.20);
            var yBot = py + mr * 0.37;
            ctx.strokeText(mk.sub, px, yBot); ctx.fillText(mk.sub, px, yBot);
          }
          if (mk.badge != null && mk.badge !== '') {
            /* Rank badge: placed outside the ring at upper-left. Radius slightly reduced and pushed out, intersecting the ring by only about 1/4, so it does not cover the leftmost digit of the upper-half win rate. */
            var br = Math.max(8, mr * 0.36);
            var bd = (mr + br * 0.75) * 0.7071;
            var bx = px - bd, by = py - bd;
            ctx.beginPath(); ctx.arc(bx, by, br, 0, Math.PI * 2);
            ctx.fillStyle = palT.badge; ctx.fill();
            ctx.lineWidth = Math.max(1.2, br * 0.2);
            ctx.strokeStyle = 'rgba(255,255,255,.92)'; ctx.stroke();
            ctx.fillStyle = '#fff';
            ctx.font = '700 ' + Math.max(7, br * 1.05) + 'px "Segoe UI",system-ui,sans-serif';
            ctx.fillText(String(mk.badge), bx, by + 0.5);
          }
          return;
        }
        ctx.fillStyle = css('--ink');
        if (mk.label) {
          ctx.font = '700 ' + mt.rf + 'px "Segoe UI",system-ui,sans-serif';
          ctx.fillText(mk.badge, px, py - mt.ph * 0.19);
          ctx.font = '600 ' + mt.ef + 'px "Segoe UI",system-ui,sans-serif';
          ctx.fillText(mk.label, px, py + mt.ph * 0.24);
        } else {
          ctx.font = '700 ' + Math.max(9, mr * 0.9) + 'px "Segoe UI",system-ui,sans-serif';
          ctx.fillText(mk.badge, px, py + 0.5);
        }
        return;
      }

      ctx.font = '700 ' + Math.max(8, mr * 0.9) + 'px "Segoe UI",system-ui,sans-serif';
      ctx.fillStyle = '#ffffff';
      ctx.fillText(mk.badge, px, py + 0.5);
      if (!mk.label) return;

      var fs = Math.max(8, gap * 0.28);
      ctx.font = '600 ' + fs + 'px "Segoe UI",system-ui,sans-serif';
      var tw = ctx.measureText(mk.label).width, th = fs * 1.1;
      var off = Math.max(3, gap * 0.07);
      var cands = [
        { x: px, y: py + mr + off + th * 0.5 },
        { x: px, y: py - mr - off - th * 0.5 },
        { x: px + mr + off + tw / 2, y: py },
        { x: px - mr - off - tw / 2, y: py },
      ];
      var pick = null;
      for (var i = 0; i < cands.length && !pick; i++) {
        var c = cands[i];
        var box = { x1: c.x - tw / 2 - 1, y1: c.y - th * 0.62, x2: c.x + tw / 2 + 1, y2: c.y + th * 0.62 };
        var clash = false;
        for (var j = 0; j < taken.length; j++) if (hits(box, taken[j])) { clash = true; break; }
        if (!clash) { pick = c; taken.push(box); }
      }
      if (!pick) pick = cands[0];
      ctx.lineWidth = Math.max(2.6, gap * 0.11);
      ctx.strokeStyle = 'rgba(255,255,255,.92)';
      ctx.strokeText(mk.label, pick.x, pick.y);
      ctx.fillStyle = '#241f1a';
      ctx.fillText(mk.label, pick.x, pick.y);
    });
  }

  /* Layer 3: translucent route preview stones (Routes PV preview / Lookahead path) - must be above scan squares and ordinary analysis marks, but still below real stones. */
  var gpv = null, psd = curColor();
  if (PV_HOVER && PV_RENDER.length) {
    var ghi = PV_HOVER.i | 0;
    if (ghi >= 0 && ghi < PV_RENDER.length) {
      gpv = PV_RENDER.slice(0, ghi + 1);
      psd = (PV_SIDE === 1 || PV_SIDE === 2) ? PV_SIDE : curColor();
    }
  }
  if (!gpv && PV_PREVIEW && PV_PREVIEW.moves.length) {
    gpv = PV_PREVIEW.moves;
    psd = (PV_PREVIEW.side === 1 || PV_PREVIEW.side === 2) ? PV_PREVIEW.side : curColor();
  }
  if (gpv && gpv.length && pvOverlayOn()) {
    ctx.save();
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
    ctx.font = '600 ' + Math.max(7, gap * 0.36) + 'px "Segoe UI",system-ui,sans-serif';
    gpv.forEach(function (p, i) {
      if (p[0] < 0 || p[1] < 0 || p[0] >= N || p[1] >= N) return;
      if (G.board[p[1]] && G.board[p[1]][p[0]]) return;
      var col = (i % 2 === 0) ? psd : 3 - psd;
      var cx = pad + p[0] * gap, cy = pad + p[1] * gap;
      ctx.globalAlpha = (col === 1) ? 0.56 : 0.66;
      ctx.beginPath(); ctx.arc(cx, cy, r, 0, Math.PI * 2);
      ctx.fillStyle = (col === 1) ? css('--blk') : css('--wht'); ctx.fill();
      ctx.globalAlpha = 1;
      ctx.lineWidth = Math.max(1.2, gap * 0.045);
      ctx.strokeStyle = (col === 1) ? 'rgba(255,255,255,.42)' : 'rgba(70,58,35,.45)';
      ctx.stroke();
      ctx.globalAlpha = 0.92;
      ctx.fillStyle = (col === 1) ? '#f4f1e8' : '#2b261c';
      ctx.fillText(String(i + 1), cx, cy);
    });
    ctx.restore();
  }

  if (PV_HOVER && pvOverlayOn()) {
    var hx = pad + PV_HOVER.x * gap, hy = pad + PV_HOVER.y * gap;
    ctx.save();
    ctx.strokeStyle = 'rgba(122,90,248,.95)';
    ctx.lineWidth = Math.max(2, gap * 0.075);
    if (ctx.setLineDash) ctx.setLineDash([gap * 0.16, gap * 0.11]);
    ctx.beginPath(); ctx.arc(hx, hy, Math.max(9, gap * 0.44), 0, Math.PI * 2); ctx.stroke();
    if (ctx.setLineDash) ctx.setLineDash([]);
    var hb = (gpv && gpv.length) ? '' : String(PV_HOVER.seq || '');
    if (hb) {
      ctx.font = '700 ' + Math.max(8.5, gap * 0.30) + 'px "Segoe UI",system-ui,sans-serif';
      ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
      ctx.lineWidth = Math.max(2.4, gap * 0.10);
      ctx.strokeStyle = 'rgba(255,255,255,.95)';
      ctx.strokeText(hb, hx, hy);
      ctx.fillStyle = '#7a5af8';
      ctx.fillText(hb, hx, hy);
    }
    ctx.restore();
  }

  if (G.fwd && G.fwd.on && G.fwd.line.length && aiDecorOn()) {
    var show = fwdShowIdx();

    if (G.fwd.kind && G.fwd.vcxAt >= 0) {
      ctx.save();
      ctx.setLineDash([Math.max(3, gap * 0.16), Math.max(2.5, gap * 0.12)]);
      ctx.lineWidth = Math.max(1.4, gap * 0.05);
      ctx.strokeStyle = 'rgba(96,146,248,.85)';
      ctx.lineJoin = 'round'; ctx.lineCap = 'round';
      ctx.beginPath();
      var dashStarted = false;
      var dFrom = Math.max(G.fwd.committed + 1, G.fwd.vcxAt);
      for (var di = dFrom; di <= show && di < G.fwd.line.length; di++) {
        var dm = G.fwd.line[di];
        var dxp = pad + dm.x * gap, dyp = pad + dm.y * gap;
        if (!dashStarted) { ctx.moveTo(dxp, dyp); dashStarted = true; }
        else ctx.lineTo(dxp, dyp);
      }
      if (dashStarted) ctx.stroke();
      ctx.restore();
    }

    if (G.fwd.vcxAt >= 0 && G.fwd.vcxMarks.length) {
      for (var mi = 0; mi < G.fwd.vcxMarks.length; mi++) {
        var mk0 = G.fwd.vcxMarks[mi];
        if (mk0.i < G.fwd.vcxAt || mk0.i > show || mk0.i <= G.fwd.committed) continue;
        if (mk0.t < 4) continue;
        var mpx = pad + mk0.x * gap, mpy = pad + mk0.y * gap;
        ctx.save();
        if (mk0.t >= 5) {
          ctx.setLineDash([Math.max(4, gap * 0.30), Math.max(3, gap * 0.18)]);
          ctx.lineWidth = Math.max(1.8, gap * 0.06);
          ctx.strokeStyle = 'rgba(59,108,242,.68)';
          ctx.beginPath(); ctx.arc(mpx, mpy, r * 1.72, 0, Math.PI * 2); ctx.stroke();
          ctx.beginPath(); ctx.arc(mpx, mpy, r * 1.22, 0, Math.PI * 2); ctx.stroke();
        } else {
          ctx.setLineDash([Math.max(3.5, gap * 0.22), Math.max(2.5, gap * 0.14)]);
          ctx.lineWidth = Math.max(1.5, gap * 0.052);
          ctx.strokeStyle = 'rgba(88,164,246,.60)';
          var hw = r * 1.62;
          ctx.beginPath(); ctx.rect(mpx - hw, mpy - hw, hw * 2, hw * 2); ctx.stroke();
        }
        ctx.restore();
      }
    }
    for (var fi = 0; fi <= show && fi < G.fwd.line.length; fi++) {

      if (fi <= G.fwd.committed) continue;
      var fm = G.fwd.line[fi];
      var fx = pad + fm.x * gap, fy = pad + fm.y * gap;

      ctx.globalAlpha = (G.fwd.vcxAt >= 0 && fi >= G.fwd.vcxAt) ? 0.8 : 0.52;
      ctx.beginPath(); ctx.arc(fx, fy, r, 0, Math.PI * 2);
      ctx.fillStyle = css(fm.c === 1 ? '--blk' : '--wht'); ctx.fill();
      var gr = ctx.createLinearGradient(fx - r, fy - r, fx + r, fy + r);
      if (fm.c === 1) { gr.addColorStop(0, 'rgba(140,200,255,.95)'); gr.addColorStop(1, 'rgba(190,150,255,.95)'); }
      else { gr.addColorStop(0, 'rgba(120,220,235,.95)'); gr.addColorStop(1, 'rgba(170,190,255,.95)'); }
      ctx.globalAlpha = 0.9;
      ctx.strokeStyle = gr;
      ctx.lineWidth = Math.max(1.2, gap * 0.035);
      ctx.stroke();

      ctx.globalAlpha = 0.98;
      ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      if (S.showNum) {

        ctx.font = '600 ' + Math.max(7, gap * 0.42) + 'px "Segoe UI",system-ui,sans-serif';
        var ng2 = ctx.createLinearGradient(fx - r, fy - r, fx + r, fy + r);
        if (fm.c === 1) { ng2.addColorStop(0, '#8ec9ff'); ng2.addColorStop(1, '#d0a8ff'); }
        else { ng2.addColorStop(0, '#17b3d4'); ng2.addColorStop(1, '#7d8fe2'); }
        ctx.fillStyle = ng2;
        ctx.fillText(String(G.fwd.base + fi + 1), fx, fy + 0.5);
      } else {
        ctx.font = '700 ' + Math.max(9, Math.round(r * 0.95)) + 'px "Segoe UI",system-ui,sans-serif';
        var ng = ctx.createLinearGradient(fx - r, fy - r, fx + r, fy + r);
        if (fm.c === 1) { ng.addColorStop(0, '#8ec9ff'); ng.addColorStop(1, '#d0a8ff'); }
        else { ng.addColorStop(0, '#4fd4ea'); ng.addColorStop(1, '#9fb2ff'); }
        ctx.fillStyle = ng;
        ctx.fillText(String(fi + 1), fx, fy + 0.5);
      }
      ctx.globalAlpha = 1;
    }
  }

  /* Layer order (user request): draw all analysis marks (scan squares / analysis circles / balance / lookahead) first, stones last - stones and the last-move mark always sit above the marks, never covered by a square or ring. */
  for (var sy = 0; sy < N; sy++) for (var sx = 0; sx < N; sx++) {
    var sc = G.board[sy][sx];
    if (!sc) continue;
    stoneDraw(ctx, pad + sx * gap, pad + sy * gap, r, sc, Math.max(0.68, gap * 0.0195),
              css('--blk'), css('--blk-edge'), css('--wht'), css('--blk'));
  }

  if (numShown() && G.moves.length) {
    ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic';
    var numPx = Math.max(8, gap * NUM_SCALE * (RVA_MODE ? 0.78 : 1));
    var numShift = RVA_MODE ? -r * 0.42 : 0;
    G.moves.forEach(function (m, i) {
      if (i === G.moves.length - 1) return;
      var sx2 = pad + m.x * gap, sy2 = pad + m.y * gap;
      var txt = String(i + 1);
      fitStoneNum(ctx, txt, numPx, r, NUM_WEIGHT);
      var numDy = numGlyphDy(ctx, txt);
      ctx.fillStyle = (m.c === 1) ? '#ffffff' : '#1a1a1a';
      ctx.fillText(txt, sx2, sy2 + numDy + numShift);
    });
  }

  if (G.moves.length) {
    var lmS = G.moves[G.moves.length - 1];
    var lxS = pad + lmS.x * gap, lyS = pad + lmS.y * gap;
    if (numShown()) {
      ctx.textAlign = 'center'; ctx.textBaseline = 'alphabetic';
      var lmTxtS = String(G.moves.length);
      fitStoneNum(ctx, lmTxtS, Math.max(10, gap * NUM_SCALE * (RVA_MODE ? 0.78 : 1)), r, Math.max(700, NUM_WEIGHT));
      var lmDyS = numGlyphDy(ctx, lmTxtS);
      ctx.fillStyle = css('--winline');
      ctx.fillText(lmTxtS, lxS, lyS + lmDyS + (RVA_MODE ? -r * 0.42 : 0));
    } else {
      ctx.fillStyle = css('--winline');
      ctx.beginPath();
      ctx.arc(lxS, lyS, Math.max(2.2, r * 0.22), 0, Math.PI * 2);
      ctx.fill();
    }
  }

  /* Thin ring for the 'previous move' in undo / redo: drawn after stones so on redo it lands on the restored stone and stays visible (Lizzie idea: the ring follows the currently displayed newest stone; line width half the original). */
  if (G.navMark && S.undoMark !== false) {
    var nm = G.navMark;
    ctx.strokeStyle = (nm.c === 1) ? 'rgba(160,105,255,.95)' : 'rgba(70,195,255,.95)';
    ctx.lineWidth = Math.max(0.7, gap * 0.0275);
    ctx.beginPath();
    ctx.arc(pad + nm.x * gap, pad + nm.y * gap, r * 0.98, 0, Math.PI * 2);
    ctx.stroke();
  }

  if (RVA_MODE) {
    try { drawRvaStoneLabels(ctx, pad, gap, r); } catch (eRvaLab) {}
    // When hovering the chart, the corresponding stone on the board is boxed with a thin dashed frame (about one grid wide)
    var hm = (RVA.hover && G.moves[RVA.hover - 1]) ? G.moves[RVA.hover - 1] : null;
    if (hm) {
      var hx = pad + hm.x * gap, hy = pad + hm.y * gap, hr = gap * 0.52;
      var hcol = (hm.c === 1) ? '#8f7bff' : '#8fdcff';
      ctx.save();
      ctx.lineCap = 'round';
      ctx.setLineDash([Math.max(3, gap * 0.11), Math.max(2.5, gap * 0.075)]);
      ctx.strokeStyle = hcol;
      // First pass: dashed frame with a glow (a subtle hint)
      ctx.lineWidth = Math.max(1.6, gap * 0.024);
      ctx.shadowColor = hcol;
      ctx.shadowBlur = Math.max(5, gap * 0.26);
      ctx.beginPath();
      ctx.arc(hx, hy, hr, 0, Math.PI * 2);
      ctx.stroke();
      // Second pass: stroke again without the shadow so the dashes themselves are solid and clearer
      ctx.shadowBlur = 0;
      ctx.lineWidth = Math.max(1.3, gap * 0.018);
      ctx.stroke();
      ctx.restore();
    }
  }

}

// The review edition draws no AI decoration by default; when Evaluate is expanded it may draw its own routes / marks
function aiDecorOn() { return !RV_MODE && !G.review && (!RVA_MODE || !!RVA.anaOpen) && S.anaData !== false; }
// Route preview overlay: the review board is in place mode, but with Evaluate open it must still preview translucent stones.
function pvOverlayOn() { return aiDecorOn() && (RVA_MODE || (S.mode !== 'place' && S.mode !== 'endgame')); }

// ---- analysis marks: thin ring + translucent fill, rank colour, win rate / score ----
var LIVE_MARK_PAL = [
  { fill: 'rgba(0,194,201,.34)',  ring: 'rgba(0,210,218,.98)' },
  { fill: 'rgba(96,200,120,.30)', ring: 'rgba(110,214,134,.96)' },
  { fill: 'rgba(196,216,86,.30)', ring: 'rgba(212,228,104,.96)' },
  { fill: 'rgba(196,216,86,.20)', ring: 'rgba(212,228,104,.80)' },
  { fill: 'rgba(196,216,86,.17)', ring: 'rgba(212,228,104,.70)' },
  { fill: 'rgba(196,216,86,.15)', ring: 'rgba(212,228,104,.62)' },
  { fill: 'rgba(196,216,86,.13)', ring: 'rgba(212,228,104,.55)' },
  { fill: 'rgba(196,216,86,.11)', ring: 'rgba(212,228,104,.48)' },
];
function drawRingLabels(ctx, px, py, r, topTxt, botTxt, fsScale, fitF) {
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
  var sc = fsScale || 1;
  var fit = fitF || 1.8;
  var fsT = Math.max(9, r * 0.56 * sc);
  ctx.font = '700 ' + fsT + 'px "Segoe UI",system-ui,sans-serif';
  while (fsT > 7.5 && ctx.measureText(topTxt).width > r * fit) {
    fsT -= 0.4;
    ctx.font = '700 ' + fsT + 'px "Segoe UI",system-ui,sans-serif';
  }
  ctx.lineWidth = Math.max(2, fsT * 0.24); ctx.strokeStyle = 'rgba(0,0,0,.55)';
  var ty = botTxt ? py - r * 0.29 : py;
  ctx.strokeText(topTxt, px, ty);
  ctx.fillStyle = '#ffffff'; ctx.fillText(topTxt, px, ty);
  if (!botTxt) return;
  var fsB = Math.max(7.5, r * 0.44 * sc);
  ctx.font = '600 ' + fsB + 'px "Segoe UI",system-ui,sans-serif';
  while (fsB > 6.5 && ctx.measureText(botTxt).width > r * fit) {
    fsB -= 0.4;
    ctx.font = '600 ' + fsB + 'px "Segoe UI",system-ui,sans-serif';
  }
  ctx.lineWidth = Math.max(1.8, fsB * 0.24); ctx.strokeStyle = 'rgba(0,0,0,.55)';
  ctx.strokeText(botTxt, px, py + r * 0.32);
  ctx.fillStyle = '#ffffff'; ctx.fillText(botTxt, px, py + r * 0.32);
}

function drawLiveMarks(ctx, marks, pad, gap) {
  marks.slice(0, 8).forEach(function (mk) {
    var px = pad + mk.x * gap, py = pad + mk.y * gap;
    var r = Math.max(9, gap * 0.47);
    var best = (mk.rank === 0);
    var pal = LIVE_MARK_PAL[Math.max(0, Math.min(LIVE_MARK_PAL.length - 1, mk.rank | 0))];
    ctx.beginPath(); ctx.arc(px, py, r, 0, Math.PI * 2);
    ctx.fillStyle = pal.fill; ctx.fill();
    ctx.lineWidth = best ? Math.max(2.2, gap * 0.072) : Math.max(1.1, gap * 0.038);
    ctx.strokeStyle = pal.ring; ctx.stroke();
    drawRingLabels(ctx, px, py, r,
      Math.round((typeof mk.wr === 'number' ? mk.wr : 0.5) * 100) + '%',
      String(mk.ev || ''));
  });
}

function drawOpenGuide(ctx, g, r) {
  var pad = g.pad, gap = g.gap, n = G.moves.length;
  var gc = (css('--guide') || '#3aa0e8');
  var zh = (S.lang !== 'en');
  ctx.save();
  ctx.strokeStyle = gc; ctx.fillStyle = gc;
  ctx.setLineDash([6, 5]);
  ctx.lineWidth = Math.max(1.3, gap * 0.045);
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
  ctx.font = '600 ' + Math.max(9, gap * 0.3) + 'px "Segoe UI",system-ui,sans-serif';
  if (OPEN.kind === 'tar') {
    var calling = OPEN.tar && (OPEN.tar.phase === 'call10' || OPEN.tar.phase === 'pickCall');
    var reg = calling ? 4 : tarRegion(n + 1);
    var a = pad + (7 - reg) * gap, b = pad + (7 + reg) * gap;
    ctx.strokeRect(a, a, b - a, b - a);
    ctx.setLineDash([]);
    var tick = gap * 0.24;
    [[a, a, 1, 1], [b, a, -1, 1], [a, b, 1, -1], [b, b, -1, -1]].forEach(function (c) {
      ctx.beginPath();
      ctx.moveTo(c[0], c[1] + c[3] * tick); ctx.lineTo(c[0], c[1]);
      ctx.lineTo(c[0] + c[2] * tick, c[1]);
      ctx.stroke();
    });
    ctx.fillText((reg * 2 + 1) + '×' + (reg * 2 + 1), pad + 7 * gap, Math.max(g.axis * 0.5, a - gap * 0.55));
    if (OPEN.tar && OPEN.tar.called.length) {
      ctx.globalAlpha = 0.55;
      ctx.setLineDash([3, 4]);
      OPEN.tar.called.forEach(function (p) {
        ctx.beginPath();
        ctx.moveTo(pad + 7 * gap, pad + 7 * gap);
        ctx.lineTo(pad + p[0] * gap, pad + p[1] * gap);
        ctx.stroke();
      });
      ctx.globalAlpha = 1;
    }
  } else if (OPEN.kind === 'yama') {
    var yc = OPEN.yama && OPEN.yama.called.length &&
             (OPEN.yama.phase === 'call' || OPEN.yama.phase === 'pick');
    if (yc) {

      ctx.setLineDash([]);
      ctx.globalAlpha = 0.9;
      OPEN.yama.called.forEach(function (p, i) {
        var cx = pad + p[0] * gap, cy = pad + p[1] * gap;
        ctx.beginPath();
        ctx.arc(cx, cy, gap * 0.34, 0, Math.PI * 2);
        ctx.stroke();
        ctx.fillText(String(i + 1), cx, cy);
      });
      ctx.globalAlpha = 1;
    } else {
      ctx.beginPath();
      ctx.arc(pad + 7 * gap, pad + 7 * gap, r * 1.6, 0, Math.PI * 2);
      ctx.stroke();
      ctx.fillText(zh ? T('guideYama') : T('guideYamaEn'),
                   pad + 7 * gap, Math.max(g.axis * 0.5, pad + 7 * gap - r * 1.6 - gap * 0.55));
    }
  } else if (OPEN.kind === 'tara') {

    var regT = tarRegion(n + 1);
    var aT = pad + (7 - regT) * gap, bT = pad + (7 + regT) * gap;
    ctx.strokeRect(aT, aT, bT - aT, bT - aT);
    ctx.setLineDash([]);
    ctx.fillText((regT * 2 + 1) + '×' + (regT * 2 + 1), pad + 7 * gap,
                 Math.max(g.axis * 0.5, aT - gap * 0.55));
  } else if (OPEN.kind === 'swap1' && n >= 1) {
    var f = G.moves[0];
    ctx.beginPath();
    ctx.arc(pad + f.x * gap, pad + f.y * gap, r * 1.55, 0, Math.PI * 2);
    ctx.stroke();
    ctx.fillText('\u21c4', pad + f.x * gap, pad + f.y * gap - r * 2.05);
    ctx.fillText(zh ? T('guideSwap') : T('guideSwapEn'), pad + 7 * gap, g.axis * 0.5);
  }
  ctx.restore();
}

function pulse() {
  if (!G.busy) { G.animId = 0; return; }
  paint();
  G.animId = requestAnimationFrame(pulse);
}
function startPulse() { if (!G.animId) G.animId = requestAnimationFrame(pulse); }

function ruleForRender() { return RV_MODE ? 0 : +S.rule; }

function exactFiveFor(rule, moverColor) {
  if (rule === 1) return true;
  if (rule === 2 || rule === 6 || rule === 7 || rule === 8) return moverColor === 1;
  return false;
}
function exactFiveRule(moverColor) { return exactFiveFor(ruleForRender(), moverColor); }
function winAt(b, x, y, c, exactlyFive) {
  var dirs = [[1, 0], [0, 1], [1, 1], [1, -1]], d, n, sx, sy, k;
  for (d = 0; d < 4; d++) {
    n = 1;
    for (k = 1; k < N; k++) {
      sx = x + dirs[d][0] * k; sy = y + dirs[d][1] * k;
      if (sx < 0 || sy < 0 || sx >= N || sy >= N || b[sy][sx] !== c) break;
      n++;
    }
    for (k = 1; k < N; k++) {
      sx = x - dirs[d][0] * k; sy = y - dirs[d][1] * k;
      if (sx < 0 || sy < 0 || sx >= N || sy >= N || b[sy][sx] !== c) break;
      n++;
    }

    if (exactlyFive ? (n === 5) : (n >= 5)) return true;
  }
  return false;
}

function winCheck(b, x, y, c) { return winAt(b, x, y, c, exactFiveFor(ruleForRender(), c)); }

function findWinLine(b, rule) {
  var dirs = [[1, 0], [0, 1], [1, 1], [1, -1]], d, c, x, y, k, sx, sy, cells, n;
  for (d = 0; d < 4; d++) {
    var dx = dirs[d][0], dy = dirs[d][1];
    for (c = 1; c <= 2; c++) {
      for (y = 0; y < N; y++) {
        for (x = 0; x < N; x++) {
          if (b[y][x] !== c) continue;
          sx = x - dx; sy = y - dy;
          if (sx >= 0 && sy >= 0 && sx < N && sy < N && b[sy][sx] === c) continue;
          cells = [{ x: x, y: y }];
          for (k = 1; k < N; k++) {
            sx = x + dx * k; sy = y + dy * k;
            if (sx < 0 || sy < 0 || sx >= N || sy >= N || b[sy][sx] !== c) break;
            cells.push({ x: sx, y: sy });
          }
          n = cells.length;
          if (exactFiveFor(rule, c) ? (n === 5) : (n >= 5)) return { c: c, dir: [dx, dy], cells: cells };
        }
      }
    }
  }
  return null;
}

var FB_MARKS = null, FB_KEY = '';

function renjuRule() { var r = ruleForRender(); return r === 2 || r === 6 || r === 7 || r === 8; }

function forbiddenMarks() {
  if (RV_MODE || !renjuRule() || G.over) return [];
  var key = S.rule + '#' + boardFp();
  if (FB_MARKS && FB_KEY === key) return FB_MARKS;
  var out = [], b = G.board;
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x]) continue;
    if (!vcxNearStone(b, x, y)) continue;
    if (vcxForbidden(b, x, y)) out.push([x, y]);
  }
  FB_MARKS = out; FB_KEY = key;
  return out;
}

function forbiddenMarksInvalidate() { FB_MARKS = null; FB_KEY = ''; }

function drawCross(ctx, cx, cy, e) {
  ctx.beginPath();
  ctx.moveTo(cx - e, cy - e); ctx.lineTo(cx + e, cy + e);
  ctx.moveTo(cx + e, cy - e); ctx.lineTo(cx - e, cy + e);
  ctx.stroke();
}

function forbiddenAt(x, y) {
  var mk = forbiddenMarks();
  for (var i = 0; i < mk.length; i++) if (mk[i][0] === x && mk[i][1] === y) return true;
  return false;
}

function drawForbiddenMarks(ctx, g) {
  var mk = forbiddenMarks();
  if (!mk.length) return;
  var pad = g.pad, gap = g.gap, e = Math.max(4, gap * 0.25);
  ctx.save();
  ctx.lineCap = 'round';
  ctx.globalAlpha = (curColor() === 1) ? 1 : 0.45;
  for (var i = 0; i < mk.length; i++) {
    var cx = pad + mk[i][0] * gap, cy = pad + mk[i][1] * gap;
    ctx.strokeStyle = 'rgba(255,255,255,.82)';
    ctx.lineWidth = Math.max(3.4, gap * 0.15);
    drawCross(ctx, cx, cy, e);
    ctx.strokeStyle = '#e23b2e';
    ctx.lineWidth = Math.max(2.2, gap * 0.095);
    drawCross(ctx, cx, cy, e);
  }
  ctx.restore();
}

function coordName(x, y) { return String.fromCharCode(97 + x) + (N - y); }

function winPoints(b, c, rule) {
  var out = [], x, y, ex = exactFiveFor(rule, c);
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x]) continue;
    if (winAt(b, x, y, c, ex)) out.push({ x: x, y: y });
  }
  return out;
}

function fourPoints(b, c, rule) {
  var out = [], x, y;
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x] || !nearAnyStone(b, x, y)) continue;
    b[y][x] = c;
    var w = winPoints(b, c, rule);
    b[y][x] = 0;
    if (w.length) out.push({ x: x, y: y });
  }
  return out;
}

function openFourPoints(b, c, rule) {
  var out = [], x, y;
  for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
    if (b[y][x] || !nearAnyStone(b, x, y)) continue;
    b[y][x] = c;
    var w = winPoints(b, c, rule);
    b[y][x] = 0;
    if (w.length >= 2) out.push({ x: x, y: y });
  }
  return out;
}

function nearAnyStone(b, x, y) {
  for (var dy = -4; dy <= 4; dy++) {
    var sy = y + dy;
    if (sy < 0 || sy >= N) continue;
    for (var dx = -4; dx <= 4; dx++) {
      var sx = x + dx;
      if (sx < 0 || sx >= N) continue;
      if (b[sy][sx]) return true;
    }
  }
  return false;
}

function mustAnswer(b, cc, cands, op, of, myFour) {

  if (findWinLine(b, engineRule())) return null;
  var i, j, w = winPoints(b, cc, engineRule());
  if (w.length) return { x: w[0].x, y: w[0].y, why: 'win' };

  if (op && op.length === 1) {
    for (i = 0; i < cands.length; i++) {
      if (cands[i].x === op[0].x && cands[i].y === op[0].y) return null;
    }
    return { x: op[0].x, y: op[0].y, why: 'block5' };
  }
  if (of && of.length && !myFour) {
    for (i = 0; i < cands.length; i++) {
      for (j = 0; j < of.length; j++) if (cands[i].x === of[j].x && cands[i].y === of[j].y) return null;
    }
    return { x: of[0].x, y: of[0].y, why: 'block4' };
  }
  return null;
}

// ---- engine bridge: one host engine, one in-flight ask, latest request wins ----
// Reply: {cands:[{x,y,score,nodes,winrate,line}], best, timeout, elapsed, nodeCount, superseded, error}.
var LocalAI = (function () {
  var seq = 0, liveSeq = 0;
  var pend = {};
  var capWait = {};
  // Analyze and Evaluate need two independent non-interfering paths (user request):
  // the host opened a **separate engine process** for evaluation (lane:"eval"). The page needs a separate in-flight slot too -
  // the old code had only the cur slot, so an evaluation live hitting an analysis live was judged busy and dropped,
  // and conversely analysis could be interrupted by evaluation's stop / TT clear. curEv holds only lane:"eval" tasks.
  var cur = null, curEv = null, wait = null;
  // Evaluate messed up the TT / did not clear it in time (user report):
  // after a persistent evaluation / analysis (op=live) finishes, the engine's internal board and TT stay on the evaluated position;
  // the next game ask must replay the full board and first send YXHASHCLEAR, otherwise evaluation's deep-search entries will
  // bias root convergence. ttDirty = the next game ask needs one clean-up.
  var ttDirty = false;
  var cfgT = 0, cfgKB = 0;
  var capsCache = null;
  function markTtDirty() { ttDirty = true; }

  function post(o) {
    if (!HOST) return false;
    try { tellHost(o); return true; } catch (e) { return false; }
  }
  function emptyRes(sup, err) {
    return { candidates: [], best: null, timeout: false, elapsed: 0, nodeCount: 0,
             superseded: !!sup, error: err || '' };
  }
  function mapRes(r) {
    r = r || {};
    var cands = (r.candidates || []).map(function (c) {
      var wrKnown = (typeof c.winrateBp === 'number' && c.winrateBp >= 0 && c.winrateBp <= 10000);
      var wr = wrKnown ? c.winrateBp / 10000 : 0.5;
      return { x: c.x, y: c.y, winrate: wr, wrKnown: wrKnown, eval: c.eval || '', depth: c.depth || 0,
               speed: r.speed || 0, nodes: r.nodes || 0,
               line: (c.pv || []).map(function (p) { return [p[0], p[1]]; }) };
    });
    var best = (r.bestX >= 0 && r.bestY >= 0) ? [r.bestX, r.bestY]
                                              : (cands.length ? [cands[0].x, cands[0].y] : null);
    return { candidates: cands, best: best, timeout: !r.finished && !r.bestEval,
             // The host's authoritative side to move derived from board parity (takes precedence when it disagrees with the request's side)
             side: (r.side === 1 || r.side === 2) ? r.side : 0,
             elapsed: r.timeMs || 0, nodeCount: r.nodes || 0, nodes: r.nodes || 0,
             depth: r.depth || 0, superseded: !!r.superseded, error: r.err || '' };
  }
  function liveOf(job, r) {
    r = r || {};
    var pvs = (r.candidates || []).map(function (c) {
      return { x: c.x, y: c.y, eval: c.eval || '', depth: c.depth || 0,
               speed: r.speed || 0, nodes: r.nodes || 0,
               line: (c.pv || []).map(function (p) { return [p[0], p[1]]; }) };
    });
    return { searching: true, t0: job.t0, cid: job.cid,
             // Only two display lanes: Evaluate (separate process) and the main lane (Analyze / play / balance).
             // sub / fwd etc. still belong to the main process and are grouped under 'main' (old behaviour, avoids orphan lanes in the dashboard).
             lane: (job.lane === 'eval') ? 'eval' : 'main', tag: job.tag,
             // Side to move: the dashboard must know who is moving to convert the eval score into 'AI viewpoint'.
             // The side in the host ack is authoritative, derived from board parity (the page's side may be corrected).
             side: (r.side === 1 || r.side === 2) ? r.side :
                   ((job.q && (job.q.side === 1 || job.q.side === 2)) ? job.q.side : 0),
             speed: r.speed || 0, nodes: r.nodes || 0, depth: r.depth || 0,
             eval: (pvs[0] && pvs[0].eval) || '', best: (pvs[0] ? [pvs[0].x, pvs[0].y] : null),
             pvs: pvs };
  }
  function emitLive(job, r) {
    if (job.liveId == null) return;
    // Evaluate lane ticks do not enter LIVE_LANES / the main dashboard - they have their own write path
    // (written in the frame callback after the dashboard is drawn). Otherwise this frame's depth / nodes / eval would overwrite
    // the Analyze dashboard (the old code hard-coded lane 'main', one source of the interference).
    if (job.lane === 'eval') return;
    try { onEngineLive(liveOf(job, r)); } catch (e) {}
  }
  function slotSet(job) {
    if (job.lane === 'eval') curEv = job; else cur = job;
  }
  function slotClear(job) {
    if (job.lane === 'eval') { if (curEv === job) curEv = null; }
    else if (cur === job) cur = null;
  }
  function startJob(job) {
    slotSet(job);
    job.t0 = Date.now();
    job.started = true;   // Actually sent to the host = the engine state may already have been changed by this round's search
    // If a game ask follows an evaluation / analysis that left a hot TT, have the host clear the TT before sending the board.
    // live / balance do not clear it themselves (keeping the TT is a benefit when analysis continues on the same position); clearHash is only explicitly set on a rule change / new game.
    if (job.op === 'ask' && ttDirty) { job.q.clearHash = true; ttDirty = false; }
    pend[job.id] = job;
    if (job.op !== 'live') {
      job.timer = setTimeout(function () {
        slotClear(job);
        delete pend[job.id];
        if (job.op === 'balance') { markTtDirty(); job.res({ moves: [], eval: null, swap: false, error: 'timeout' }); }
        else job.rej(new Error('timeout'));
        pump();
      }, job.timeoutMs);
    }
    if (!post({ engine: 1, op: job.op || 'ask', id: job.id, q: job.q })) {
      clearTimeout(job.timer); delete pend[job.id]; slotClear(job);
      if (job.op === 'balance') { markTtDirty(); job.res({ moves: [], eval: null, swap: false, error: 'engine unavailable' }); }
      else if (job.onEnd) { try { job.onEnd({ error: 'engine unavailable', stopped: true }); } catch (e) {} }
      else job.rej(new Error('engine unavailable'));
      pump();
    }
  }
  function endJob(job, res) {
    if (!job) return;
    // A non-game search (evaluation / analysis / balance) ending = the engine's internal board can no longer be trusted => clear the TT before the next game ask.
    // Only a task actually sent to the host could have touched the engine board / TT; locally pre-empted queued tasks do not set the dirty flag,
    // otherwise every game start would needlessly clear a 1.5 GB TT and lose all hot entries.
    if (job.started && job.op === 'balance') markTtDirty();
    if (job.onEnd) { try { job.onEnd(res || {}); } catch (e) {} return; }
    try { job.res(res); } catch (e) {}
  }
  function stopLiveJob(job) {
    if (!job) return;
    var isEv = (job.lane === 'eval');
    if (wait === job) { wait = null; endJob(job, { stopped: true }); return; }
    var running = isEv ? (curEv === job) : (cur === job);
    if (job.id != null && pend[job.id]) { delete pend[job.id]; clearTimeout(job.timer); running = true; }
    slotClear(job);
    // Stop must name the lane - an evaluation stop hits only the separate process,
    // whereas the old implementation's q:{} also STOPped the main lane's in-flight analysis search.
    // 'Queued exclusive' (2026-11-01): live=1 tells the host this is a low-priority analysis / eval stop request,
    // so the host will not interrupt a running move search because of it (otherwise a half-computed move is chopped up = less and less accurate).
    if (running) { try { post({ engine: 1, op: 'stop', id: ++seq, q: { lane: isEv ? 'eval' : 'main', live: 1 } }); } catch (e) {} }
    endJob(job, { stopped: true });
    pump();
  }
  function pump() {
    if (cur || !wait) return;
    // the AI move has the engine while it thinks - a queued live job must not jump ahead
    if (G.busy && wait.op === 'live') return;
    var j = wait; wait = null; startJob(j);
  }
  function makeJob(body, timeoutMs, res, rej, op) {
    var b = body || {};
    // lane only accepts 'eval' (separate engine process); everything else belongs to the main lane.
    var lane = (b.lane === 'eval') ? 'eval' : 'main';
    var q = { board: b.board,
              side: (b.side === 1 || b.side === 2) ? b.side : 0,
              rule: b.rule | 0,
              budgetMs: Math.max(200, b.turnMs | 0),
              // Time semantics use only the two official protocol limits (host does no conversion):
              // budgetMs -> INFO TIMEOUT_TURN (per-move time), matchMs -> INFO TIMEOUT_MATCH (whole-game limit).
              // The total limit is sent only when dyn=1 (plenty of match time => engine's ample branch uses the full per-move time;
              // tight => official non-ample split adapts and wraps up); dyn=0 => TIMEOUT_MATCH 0 (turn-only).
              dyn: (b.dyn === 0) ? 0 : 1,
              matchMs: (b.matchMs > 0) ? (b.matchMs | 0) : 600000,
              key: b.key || 0,
              lane: lane };
    if (op === 'balance') {
      q.topN = 1; q.pondering = false;
      q.mode = (b.mode === 'two') ? 'two' : 'one';
      q.bias = b.bias | 0;
    } else {
      q.topN = Math.max(1, Math.min(8, b.topN | 0));
      q.pondering = !b.noPonder;
      if (b.scan) q.mode = 3;
    }
    if (op === 'live' || b.live) { q.live = true; q.pondering = false; }
    // Evaluation / play boundary: the host first STOP -> YXHASHCLEAR -> then sends the board.
    if (b.clearHash) q.clearHash = true;
    return { id: ++seq, timer: null, res: res, rej: rej, op: op || 'ask', lane: lane,
             liveId: (b.liveId == null ? null : b.liveId), tag: b.tag || '', cid: b.cid || '',
             exclusive: !!b.exclusive, timeoutMs: timeoutMs || 20000, t0: Date.now(), q: q };
  }
  function submit(job) {
    // The Evaluate lane is independent of the main lane - not affected by the main lane's G.busy / cur / wait.
    // Within one lane the newest position still wins: an old evaluation is invalidated on the spot (the host also STOPs its own process).
    if (job.lane === 'eval') {
      if (curEv) {
        var oldEv = curEv; curEv = null;
        delete pend[oldEv.id]; clearTimeout(oldEv.timer);
        endJob(oldEv, emptyRes(true));
      }
      startJob(job);
      return;
    }
    if (job.op === 'live') {
      // While the AI is thinking (G.busy), the engine is exclusively owned by that ask - persistent analysis only queues,
      // it must never pre-empt. The old behaviour pushed that ask into [superseded]/empty result, the page judged 'engine not ready',
      // and the AI then did tens of seconds of retry backoff - seen as 'suddenly slow and dumb'.
      if (G.busy) {
        // One root cause of 'clicked but no analysis': this branch originally handled only wait being live;
        // if wait was a normal ask (no onEnd) it was **silently overwritten** and its promise never settled;
        // more commonly a queued live task was left unpumped after G.busy cleared and never started.
        if (wait) endJob(wait, wait.op === 'live' ? { busy: true, stopped: true } : emptyRes(true));
        wait = job; return;
      }
      if (cur) { endJob(job, { busy: true, stopped: true }); return; }
      startJob(job);
      return;
    }
    if (wait) { endJob(wait, emptyRes(true)); wait = null; }
    if (cur && cur.op === 'live') {
      var oldL = cur; cur = null; delete pend[oldL.id]; clearTimeout(oldL.timer);
      try { post({ engine: 1, op: 'stop', id: ++seq, q: {} }); } catch (e) {}
      endJob(oldL, emptyRes(true));
      startJob(job);
      return;
    }
    if (!cur) { startJob(job); return; }
    if (job.exclusive && !cur.exclusive) {
      var old = cur; cur = null; delete pend[old.id];
      clearTimeout(old.timer);
      try { post({ engine: 1, op: 'stop', id: ++seq, q: {} }); } catch (e) {}
      endJob(old, emptyRes(true));
      startJob(job);
      return;
    }
    wait = job;
  }
  function ask(body, timeoutMs) {
    return new Promise(function (res, rej) { submit(makeJob(body, timeoutMs, res, rej, 'ask')); });
  }
  function balance(body, timeoutMs) {
    return new Promise(function (res, rej) { submit(makeJob(body, timeoutMs, res, rej, 'balance')); });
  }
  function caps() {
    return new Promise(function (resolve) {
      var id = ++seq;
      capWait[id] = resolve;
      if (!post({ engine: 1, op: 'caps', id: id, q: {} })) { delete capWait[id]; resolve(null); return; }
      setTimeout(function () {
        if (capWait[id]) { delete capWait[id]; resolve(capsCache); }
      }, 8000);
    });
  }
  function balanceResOf(r) {
    r = r || {};
    var pts = (r.pts || []).map(function (p) { return [p[0], p[1]]; });
    var ev = r.bestEval, num = null;
    if (typeof ev === 'string' && ev) {
      if (/^[+-]?M/.test(ev)) num = (ev.charAt(0) === '-') ? -1000 : 1000;
      else { var n = parseInt(ev, 10); num = isNaN(n) ? null : n; }
    }
    return { moves: pts, eval: num, swap: !!r.swap, error: r.err || '', depth: r.depth || 0 };
  }
  function onAck(m) {
    if (!m || !m.id) return;
    if (m.op === 'caps') {
      var cw = capWait[m.id];
      if (cw) { delete capWait[m.id]; capsCache = m.res || null; cw(capsCache); }
      return;
    }
    var job = pend[m.id];
    if (!job) return;
    delete pend[m.id];
    clearTimeout(job.timer);
    slotClear(job);
    if (job.op === 'balance') {
      var br = balanceResOf(m.res);
      if (m.ok === false && m.err) br.error = String(m.err);
      // A balance search also changes the engine's internal board (YXBALANCETWO paired search),
      // and its TT is full of 'balance position' entries - a normal ack path bypasses endJob,
      // so mark it dirty here explicitly to guarantee the next game ask first sends YXHASHCLEAR.
      markTtDirty();
      job.res(br);
      pump();
      return;
    }
    if (job.liveId != null && job.lane !== 'eval') {
      // Evaluate lane data never goes through LIVE_LANES / the main dashboard (its teardown is handled by
      // each task's own onEnd), otherwise stopping it would clear the Analyze dashboard.
      try { onEngineLive({ lane: 'main', tag: job.tag, searching: false }); } catch (e) {}
    }
    if (m.ok === false) {
      var er = String(m.err || 'engine error');
      if (job.op === 'live' || job.onEnd) {
        endJob(job, { superseded: (er === 'superseded'), stopped: true, error: er });
      } else if (er === 'superseded') job.res(emptyRes(true));
      else if (er === 'search timeout') {
        var tr = (m.res && (m.res.candidates || []).length) ? mapRes(m.res)
                                                            : emptyRes(false, 'search timeout');
        tr.timeout = true;
        job.res(tr);
      }
      else job.rej(new Error(er));
    } else if (job.op === 'live' || job.onEnd) {
      endJob(job, mapRes(m.res));
    } else {
      job.res(mapRes(m.res));
    }
    pump();
  }
  function onTickMsg(m) {
    if (!m || m.phase !== 'tick' || !m.id) return;
    var job = pend[m.id];
    if (!job) return;
    if (m.res) {
      job.last = m.res;
      if (job.onTick) { try { job.onTick(mapRes(m.res)); } catch (e) {} }
    }
    emitLive(job, m.res);
  }
  function failAll(err) {
    var dying = [cur, curEv];
    cur = null; curEv = null;
    for (var i = 0; i < dying.length; i++) {
      var d = dying[i];
      if (!d) continue;
      clearTimeout(d.timer); delete pend[d.id];
      if (d.onEnd) { try { d.onEnd({ stopped: true, error: String(err) }); } catch (e) {} }
      else { try { d.rej(err); } catch (e) {} }
    }
    for (var k in pend) {
      clearTimeout(pend[k].timer);
      if (pend[k].onEnd) { try { pend[k].onEnd({ stopped: true, error: String(err) }); } catch (e) {} }
      else { try { pend[k].rej(err); } catch (e) {} }
    }
    pend = {};
    if (wait) {
      var w = wait; wait = null;
      if (w.onEnd) { try { w.onEnd({ stopped: true, error: String(err) }); } catch (e) {} }
      else { try { w.rej(err); } catch (e) {} }
    }
  }
  return {
    boot: function () { caps(); return HOST; },
    isReady: function () { return !!(capsCache && capsCache.available) || HOST; },
    nextLiveId: function () { return ++liveSeq; },
    analyze: function (body, ms) {
      if (window.__GB_TEST__) return Promise.reject(new Error('stub: no engine in test'));
      if (!HOST) return Promise.reject(new Error('engine unavailable'));
      return ask(body, Math.max(9000, ms || 20000));
    },
    live: function (body, onTick, onEnd) {
      if (window.__GB_TEST__ || !HOST) {
        if (onEnd) { try { onEnd({ error: 'engine unavailable', stopped: true }); } catch (e) {} }
        return { stop: function () {} };
      }
      var job = makeJob(body, 0, function () {}, function () {}, 'live');
      job.onTick = onTick || null; job.onEnd = onEnd || null;
      submit(job);
      return { stop: function () { stopLiveJob(job); } };
    },
    // Balance search that keeps running: op=balance with q.live so the host drops the budget cap,
    // plus tick callbacks - the picks are re-read from every streamed PV block.
    balanceLive: function (body, onTick, onEnd) {
      if (window.__GB_TEST__ || !HOST) {
        if (onEnd) { try { onEnd({ error: 'engine unavailable', stopped: true }); } catch (e) {} }
        return { stop: function () {} };
      }
      var job = makeJob(body, 3700000, function () {}, function () {}, 'balance');
      job.onTick = onTick || null; job.onEnd = onEnd || null;
      submit(job);
      return { stop: function () { stopLiveJob(job); } };
    },
    balance: function (body, ms) {
      if (window.__GB_TEST__) return Promise.reject(new Error('stub: no engine in test'));
      if (!HOST) return Promise.reject(new Error('engine unavailable'));
      return balance(body, Math.max(9000, ms || 20000));
    },
    config: function (threads, hashMB, weights, extra) {
      cfgT = threads || 0; cfgKB = (hashMB || 0) * 1024;
      extra = extra || {};
      post({ engine: 1, op: 'config', id: ++seq,
             q: { threads: cfgT, hashMB: Math.round(cfgKB / 1024), weights: weights || '',
                  caution: extra.caution, maxDepth: extra.maxDepth, maxNodes: extra.maxNodes,
                  variant: extra.variant || '' } });
    },
    restart: function () {
      post({ engine: 1, op: 'stop', id: ++seq, q: { lane: 'main' } });
      // Evaluation runs on its own process; reconnecting the main engine should not interrupt it; only its own stop stops it.
      markTtDirty();
      failAll(new Error('engine reconnecting'));
    },
    // Boundaries that 'start a completely new game' (new game / empty board / leaving place mode) force the next ask to clear the TT.
    markDirty: function () { markTtDirty(); },
    kick: function () { try { pump(); } catch (e) {} },
    stopLane: function (lane) {
      // Only Evaluate has its own process; sub / fwd / main all use the main engine.
      post({ engine: 1, op: 'stop', id: ++seq, q: { lane: (lane === 'eval') ? 'eval' : 'main' } });
    },
    relay: function (m) {
      if (!m) return;
      if (m.type === 'engineAck') onAck(m);
      else if (m.type === 'engineAsk') onTickMsg(m);
    },
  };
})();

// 'Clicked but no analysis' page-side fix: queued live tasks were only pumped when the 'current job ended';
// G.busy is cleared across many early-exit branches (move / undo / no candidates / no AI side...),
// missing any one meant the queued task never started (button lit but nothing happened). A low-frequency watchdog covers all:
// pump() itself is idempotent (returns if cur exists), so a 600 ms tick is negligible.
try { setInterval(function () { LocalAI.kick(); }, 600); } catch (e) {}

function apiBalance(body, ms) {
  if (window.__GB_TEST__) return Promise.reject(new Error('stub: no engine in test'));
  return LocalAI.balance(body, ms);
}
var RAPFI_MATE = 30000;
var RAPFI_MATE_MAX_PLY = 500;
var RAPFI_EVAL_MAX = 6000;
// Absurd mate distances like M2234 appearing in analysis (user report):
// a 15x15 board has at most 225 moves, so a mate distance cannot exceed that. The engine occasionally pulls dirty scores
// like M2234 from the TT / opening book; meaningless to users: when the distance is too long show only 'Win / Loss',
// no longer print the inflated move count in the UI.
var RAPFI_MATE_FMT_MAX = 225;
function fmtMatePly(sign, ply) {
  var p = Math.round(+ply);
  if (!isFinite(p) || p < 0) p = 0;
  if (p > RAPFI_MATE_FMT_MAX) return sign + 'M';
  return sign + 'M' + p;
}

var RIF_OPENINGS = [

  { w: [8, 7], b: [6, 7] }, { w: [8, 7], b: [7, 9] }, { w: [8, 7], b: [6, 6] },
  { w: [8, 7], b: [6, 8] }, { w: [8, 7], b: [9, 5] }, { w: [8, 7], b: [7, 6] },
  { w: [8, 7], b: [8, 6] }, { w: [8, 7], b: [6, 9] }, { w: [8, 7], b: [5, 8] },
  { w: [8, 7], b: [9, 8] }, { w: [8, 7], b: [5, 7] }, { w: [8, 7], b: [8, 9] },
  { w: [8, 7], b: [5, 5] },

  { w: [8, 8], b: [6, 7] }, { w: [8, 8], b: [6, 8] }, { w: [8, 8], b: [9, 6] },
  { w: [8, 8], b: [6, 6] }, { w: [8, 8], b: [9, 9] }, { w: [8, 8], b: [10, 7] },
  { w: [8, 8], b: [7, 6] }, { w: [8, 8], b: [8, 5] }, { w: [8, 8], b: [10, 10] },
  { w: [8, 8], b: [5, 8] }, { w: [8, 8], b: [6, 9] }, { w: [8, 8], b: [8, 9] },
  { w: [8, 8], b: [5, 6] }
];
function evalNum(ev) {
  if (ev === null || ev === undefined) return NaN;
  var s = String(ev).trim();
  if (!s || /^(VAL_NONE|VAL_INF|-VAL_INF)$/i.test(s)) return NaN;
  var m = /^([+-]?)M(\d+|\*)$/i.exec(s);
  if (m) {
    var ply = (m[2] === '*') ? RAPFI_MATE_MAX_PLY
                             : Math.max(1, Math.min(RAPFI_MATE_MAX_PLY, parseInt(m[2], 10)));
    var mv = RAPFI_MATE - ply;
    return (m[1] === '-') ? -mv : mv;
  }
  var v = parseFloat(s.replace('+', ''));
  if (isNaN(v)) return NaN;
  return Math.max(-RAPFI_EVAL_MAX, Math.min(RAPFI_EVAL_MAX, v));
}

function boardFp() {
  var n = G.moves.length, l = n ? G.moves[n - 1] : null;
  return n + ':' + (l ? l.x + ',' + l.y : '-');
}

function fmtEval(ev) {
  var s = String(ev == null ? '' : ev).trim();
  if (!s) return '';
  var m = /^([+-]?)M(\d+|\*)$/i.exec(s);
  if (m) {
    var sg = (m[1] === '-') ? '-' : '+';
    return (m[2] === '*') ? (sg + 'M') : fmtMatePly(sg, parseInt(m[2], 10));
  }
  var n = parseFloat(s.replace('+', ''));
  if (isNaN(n)) return s.slice(0, 5);
  if (n > RAPFI_EVAL_MAX) n = RAPFI_EVAL_MAX;
  else if (n < -RAPFI_EVAL_MAX) n = -RAPFI_EVAL_MAX;
  return (n > 0 ? '+' : '') + Math.round(n);
}
/* Convert an engine score string to the opponent's viewpoint (for the second balance ring): flip sign, keep the M mate format. E.g. '+18' -> '-18'; '-M3' -> '+M3'; 'M5' -> '-M5'. */
function flipEvalText(ev) {
  var s = String(ev == null ? '' : ev).trim();
  if (!s) return '';
  var m = /^([+-]?)M(\d+|\*)$/i.exec(s);
  if (m) return fmtEval((m[1] === '-') ? ('M' + m[2]) : ('-M' + m[2]));
  var n = parseFloat(s.replace('+', ''));
  if (isNaN(n)) return s;
  return fmtEval(-n);
}
// ---- evaluation curve: black / white lines, self-rescaling axis ----
function pushCurve(ply, vFromMover, moverIsBlack) {
  var b = moverIsBlack ? vFromMover : -vFromMover;
  G.curve = G.curve.filter(function (p) { return p.i !== ply; });
  G.curve.push({ i: ply, b: b, w: -b });
  G.curve.sort(function (a, c) { return a.i - c.i; });

  if (linkSessionOn()) {
    try { tellHost({ type: 'linkEval', curve: G.curve.map(function (p) {
      return { i: p.i, b: Math.max(-999, Math.min(999, Math.round(p.b))) }; }) }); } catch (e) {}
  }
}

function engineRule() {
  var r = +S.rule;
  if (r === 6 || r === 7 || r === 8) return 2;
  return (r === 0 || r === 1 || r === 2 || r === 5) ? r : 0;
}

async function analyze(turnMs, topN, lane, side, tag, opt) {

  if (linkSessionOn()) return Promise.reject(new Error('link session: main analyze paused'));
  try { bgThinkStop(); } catch (eBG) {}
  // A one-shot ask must own the engine. Persistent analysis (live) is a 1-hour task; if it does not yield,
  // its re-send every ~350 ms keeps pre-empting that ask (measured acks all [superseded], depth 16-19 while a hot TT reaches 24-26)
  // => the AI plays badly. Stop analysis, ask, then resume automatically.
  var liveWasOn = !!(typeof LIVE_AN !== 'undefined' && LIVE_AN && LIVE_AN.on);
  if (liveWasOn && !(opt && opt.keepLive)) { try { liveAnaStopJob(); } catch (eLS) {} }
  var ply = G.moves.length;
  var effSide = (side === 1 || side === 2) ? side : curColor();
  try {
    var r = await LocalAI.analyze({

      board: (opt && opt.board) || G.board, moveList: [],
      matchMs: 600000, turnMs: turnMs, timeUsedMs: 0,
      dyn: S.dynTime !== false ? 1 : 0,
      topN: topN, rule: engineRule(), cid: 'calc-' + ply + (lane ? '-' + lane : ''),
      lane: lane || 'main', side: (side === 1 || side === 2) ? side : 0,
      liveId: LocalAI.nextLiveId(), tag: tag || '',

      exclusive: !!(opt && opt.exclusive),

      urgent: (opt && opt.user) ? 'user' : !!(opt && opt.urgent),
      noPonder: (opt && opt.noPonder !== undefined) ? !!opt.noPonder : true,
    }, Math.max(9000, turnMs + 9000));
    if (r && r.candidates) r.candidates.forEach(function (c) { if (c) c.side = effSide; });
    if (G.engineOffline) { G.engineOffline = false; G.retryLeft = null; refreshUI(); }
    return r;
  } catch (e) {

    if (!RV_MODE && !G.review) noteEngineDown();
    throw e;
  } finally {
    // engine is free again -> put the residency analysis back on duty
    try { if (liveWasOn && LIVE_AN.on) liveAnaScheduleRetry(200); } catch (eLR) {}
  }
}

function aiTurnBudget() {
  return Math.max(300, S.turnMs || 2000);
}

function heatBudget() {
  var base = (S.turnMs || 2000) * 0.5;
  return Math.max(900, Math.min(4000, Math.round(base)));
}

var HEAT_PAL = [
  ['rgba(0,191,165,.66)', 'rgba(120,200,80,.50)'],
  ['rgba(0,191,165,.66)', 'rgba(120,200,80,.50)', 'rgba(255,179,193,.55)'],
  ['rgba(0,191,165,.60)', 'rgba(120,200,80,.55)', 'rgba(255,179,193,.55)', 'rgba(255,200,215,.42)'],
];

var ANA_PAL = [
  { badge: 'rgba(0,170,178,.95)',  ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(70,168,96,.95)',   ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(150,172,40,.95)',  ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(150,172,40,.95)',  ring: 'rgba(255,255,255,.95)' },
  { badge: 'rgba(150,172,40,.95)',  ring: 'rgba(255,255,255,.95)' },
];
var ANA_BAL = { badge: 'rgba(124,77,255,.95)', ring: 'rgba(255,255,255,.95)' };

function anaInlineMetrics(ctx, mk, mr) {
  var multi = String(mk.badge).length > 1;

  var rf = Math.max(7, mr * 0.5);
  var ef = Math.max(7, mr * 0.58);
  var efMin = Math.max(7, mr * 0.32);

  var lim = multi ? mr * 2.2 : mr * 1.7;
  ctx.font = '600 ' + ef + 'px "Segoe UI",system-ui,sans-serif';
  while (mk.label && ef > efMin && ctx.measureText(mk.label).width > lim) {
    ef -= 0.5;
    ctx.font = '600 ' + ef + 'px "Segoe UI",system-ui,sans-serif';
  }
  var bw = 0, lw = 0;
  ctx.font = '700 ' + rf + 'px "Segoe UI",system-ui,sans-serif';
  bw = ctx.measureText(mk.badge).width;
  if (mk.label) {
    ctx.font = '600 ' + ef + 'px "Segoe UI",system-ui,sans-serif';
    lw = ctx.measureText(mk.label).width;
  }
  var pw, ph;
  if (multi) { pw = Math.min(Math.max(bw, lw) + mr * 0.9, mr * 2.35); ph = mr * 1.9; }
  else { pw = mr * 2; ph = mr * 2; }
  return { multi: multi, rf: rf, ef: ef, pw: pw, ph: ph };
}

var HEAT_FAST_MS = 260;

function clearHeat() {
  G.heatGen++;
  G.heat = [];
  G.nums = [];
  G.think = [];
}

function clearCoach() {
  G.coachGen++;
  G.coach = [];
}

async function coachPass(gen, fp, ms) {
  try {

    var r = await analyze(ms, 8, 'main', curColor(), T('tagCoach'), { exclusive: true, noPonder: true });
    var cs = (r && r.candidates) || [];
    if (gen !== G.coachGen || fp !== boardFp()) return false;
    if (!cs.length) return false;
    G.coach = cs.map(function (c, i) {
      return { x: c.x, y: c.y, tier: 1 + Math.floor(i * 4 / cs.length), ev: fmtEval(c.eval) };
    });
    return true;
  } catch (e) { return false; }
}

var COACH_MAX_MS = 8000;
async function refreshCoach() {

  if (linkSessionOn()) { clearCoach(); return; }

  var want = S.coach && !aiVsAi() && S.mode !== 'place' && S.mode !== 'endgame' &&
             !G.review && !RV_MODE && !G.over;
  if (!want) { clearCoach(); return; }
  if (isAiColor(curColor())) { clearCoach(); return; }
  if (G.busy) return;
  var gen = ++G.coachGen;
  var fp = boardFp();
  var got = await coachPass(gen, fp, HEAT_FAST_MS);
  if (gen !== G.coachGen) return;
  if (got) paint();
  if (gen !== G.coachGen || fp !== boardFp()) return;
  if (S.coach && !G.busy && !G.over && !isAiColor(curColor())) {
    var got2 = await coachPass(gen, fp, heatBudget());
    if (gen !== G.coachGen) return;
    if (got2) paint();
  }
}

var gAiGen = 0;
async function aiMove() {
  if (G.busy) return;
  if (G.moves.length === 0 && curColor() === 1) {
    // (4.47 fix) the tengen open: G.size never existed, so an empty-board AI-black used to
    // throw "reading 'NaN'" inside place() and the engine never moved at all
    var cx = Math.floor(N / 2), cy = Math.floor(N / 2);
    place(cx, cy, false, true);
    return;
  }
  var myGen = ++gAiGen;
  G.busy = true;
  G.think = G.nums.length ? G.nums.map(function (n) { return { x: n.x, y: n.y }; }) : [];
  startPulse();
  setTurnPill(T('thinking'));

  try {
    var t0 = Date.now();

    var budget = aiTurnBudget();
    var wasRecon = !!G.reconBoost;
    if (wasRecon) { G.reconBoost = false; }
    // Re-ask immediately when pre-empted (superseded) - the old implementation treated such an empty result as
    // 'engine not ready' and jumped into tens of seconds of backoff; in a game that looked like the AI freezing or playing randomly.
    var r = null, cs = [];
    for (var att = 0; att < 3; att++) {
      r = await analyze(budget, 1, null, curColor(), T('tagAiMove'),
                        { exclusive: true, urgent: true, noPonder: !S.bgThink || aiVsAi() });
      cs = (r && r.candidates) || [];
      if (cs.length) break;
      if (!(r && r.superseded)) break;
    }

    if (myGen !== gAiGen) { G.think = []; G.busy = false; refreshUI(); return; }

    if (S.paused) { G.think = []; G.busy = false; setTurnPill(T('paused')); refreshUI(); return; }
    if (!cs.length) { setStat(null, T('offline')); G.busy = false; refreshUI(); return; }
    var c0 = cs[0];
    c0.timeMs = Date.now() - t0;
    var best = r.best || [c0.x, c0.y];
    G.lastStat = c0;
    var moverIsBlack = (G.moves.length % 2 === 0);
    pushCurve(G.moves.length, evalNum(c0.eval), moverIsBlack);
    G.redo = [];
    place(best[0], best[1], false, true);

    if (linkSessionOn() && S.linkAuto && !G.over) {
      adFireAt(best[0], best[1], linkBoardFp(G.board), false, false);
    }
    setStat(c0, null);

    clearHeat();
    clearCoach();
    if (settleMove()) { G.busy = false; paint(); bgThinkKick(180); return; }
    paint();
  } catch (e) {
    setStat(null, T('offline'));
  }
  G.busy = false;
  try { LocalAI.kick(); } catch (eK) {}
  refreshUI();

  if (S.coach && !G.over) refreshCoach().then(paint);
  chainAiIfNeeded();
}

function chainAiIfNeeded() {

  if (linkSessionOn()) return;

  if (G.sideSettle) return;
  if (RV_MODE || S.mode !== 'pve' || S.paused || G.review || G.over || G.busy) return;
  if (openActive()) return;
  if (!isAiColor(curColor())) return;
  setTimeout(function () {
    if (G.sideSettle) return;
    if (RV_MODE || S.mode !== 'pve' || S.paused || G.review || G.over || G.busy) return;
    if (!isAiColor(curColor())) return;
    aiMove();
  }, 220);
}

async function aiAssistOnce() {

  if (G.busy || G.review || G.over || openActive() ||
      S.mode === 'place' || S.mode === 'endgame') return;

  if (S.mode === 'pve' && isAiColor(curColor())) { aiMove(); return; }
  var myGen = ++gAiGen;
  G.busy = true;
  G.think = G.nums.length ? G.nums.map(function (n) { return { x: n.x, y: n.y }; }) : [];
  startPulse();
  setTurnPill(T('thinking'));
  try {
    var t0 = Date.now();

    var ab = aiTurnBudget();
    var r = await analyze(ab, 1, null, curColor(), T('tagAssist'), { exclusive: true, urgent: true });
    if (myGen !== gAiGen) { G.think = []; G.busy = false; refreshUI(); return; }
    if (S.paused) { G.think = []; G.busy = false; setTurnPill(T('paused')); refreshUI(); return; }
    var cs = (r && r.candidates) || [];
    if (!cs.length) { setStat(null, T('offline')); G.busy = false; refreshUI(); return; }
    var c0 = cs[0];
    c0.timeMs = Date.now() - t0;
    var best = r.best || [c0.x, c0.y];
    G.lastStat = c0;
    var moverIsBlack = (G.moves.length % 2 === 0);
    pushCurve(G.moves.length, evalNum(c0.eval), moverIsBlack);
    G.redo = [];
    place(best[0], best[1]);
    setStat(c0, null);
    clearHeat();
    clearCoach();
    if (settleMove()) { G.busy = false; paint(); bgThinkKick(180); return; }
    paint();
  } catch (e) {
    setStat(null, T('offline'));
  }
  G.busy = false;
  refreshUI();
  if (S.coach && !G.over) refreshCoach().then(paint);
}

function place(x, y, fromRedo, byAI) {
  if (x < 0 || y < 0 || x >= N || y >= N) return false;
  if (G.board[y][x]) return false;
  /* Placing a stone while a scan is running: invalidate old squares / routes immediately, then restart a scan on the new position. */
  var wasScan = !byAI && !fromRedo && G.ana.busy && G.ana.kind === 'defend';

  if (!fromRedo) G.redo = [];

  var c = (S.mode === 'endgame' && !S.egSeq) ? (S.egColor || 1) : curColor();
  G.board[y][x] = c;
  G.moves.push({ x: x, y: y, c: c });
  G.navMark = null;
  PV_PREVIEW = null;
  LIVE_AN.t0 = 0;

  G.heat = G.heat.filter(function (h) { return !G.board[h.y][h.x]; });

  G.ana.gen++;
  if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
  G.ana.defWinUntil = 0; G.ana.defRefining = false;
  if (G.ana.kind === 'bal' && G.ana.marks.length) {
    /* Static balance marks: no countdown here. paint() hides each mark as soon as a stone of
       its own colour lands on it, so a wrong-colour move changes nothing and an undo restores it. */
    var hitBal = false;
    for (var bi = 0; bi < G.ana.marks.length; bi++) {
      var bm = G.ana.marks[bi];
      if (bm.x === x && bm.y === y && balMarkMatched(bm)) { hitBal = true; break; }
    }
    G.ana.busy = false;
    if (hitBal && !balMarksLeft()) renderAna(T('balAllDone'), true);
  } else {
    G.ana.busy = false; G.ana.kind = '';
    anaReset();
  }
  liveAnaBoardChanged();
  balBoardChanged();
  bgThinkKick(140);
  paint();

  if (G.fwd && G.fwd.on && !G.fwd.hold) fwdQueue();
  if (wasScan && !G.over) setTimeout(function () {
    if (S.mode === 'place' || S.mode === 'endgame') return;
    try { anaDefend(true); } catch (e) {}
  }, 0);
  return true;
}

function hoverFromEvent(ev) {
  var rect = els.board.getBoundingClientRect();

  return cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
}
function bindBoardHover() {
  els.board.addEventListener('mousemove', function (ev) {
    var h = hoverFromEvent(ev), c = G.hover;
    if (!h && !c) return;
    if (h && c && h.x === c.x && h.y === c.y) return;
    G.hover = h; paint();
  });
  els.board.addEventListener('mouseleave', function () {
    if (!G.hover) return;
    G.hover = null; paint();
  });
}

function onBoardClick(ev) {
  var rect = els.board.getBoundingClientRect();
  var g = geom();
  var px = ev.clientX - rect.left, py = ev.clientY - rect.top;
  var hit = cellAt(px, py);
  if (!hit) return;
  var x = hit.x, y = hit.y;
  liveAnaTouch();

  if (G.review && G.review.kind === 'recite') { reciteStep(x, y); return; }
  if (G.review) return;
  if (G.busy) return;
  if (G.over) return;

  if (S.mode === 'pve' && aiVsAi()) { setStat(null, T('sideHintBoth')); return; }

  if (openActive()) {
    var cp = openCallPhase();
    if (cp) {
      if (cp.mode === 'call') openToggleCall(cp.set, cp.cap, x, y);
      else pickCallAt(cp.set, x, y);
      return;
    }
    if (openForbid(x, y)) { setStat(null, T('ofRegion')); paint(); return; }
  }

  if (S.mode === 'pve' && curColor() === 1 && renjuRule() && forbiddenAt(x, y)) {
    setStat(null, T('fbBlocked')); paint(); return;
  }
  if (!place(x, y)) return;
  G.redo = [];
  afterMove();
}

function settleMove() {
  var last = G.moves[G.moves.length - 1];
  if (last && winCheck(G.board, last.x, last.y, last.c)) {
    G.over = true;
    G.think = [];
    clearHeat();
    setStat(G.lastStat, T('over') + ' · ' + winTextFor(last.c));
    persistGame();
    refreshUI();
    return true;
  }
  persistGame();
  return false;
}

function winTextFor(winColor) {
  var my = myColor();
  if (my === 1 || my === 2) return (winColor === my) ? T('youWin') : T('youLose');
  return (winColor === 1 ? T('fwdBlack') : T('fwdWhite')) + ' ' + T('youWin');
}

function afterMove() {
  clearCoach();
  if (settleMove()) { paint(); return; }
  refreshUI();
  G.retryLeft = null;
  if (openActive() && openStep()) { paint(); return; }
  if (S.paused) return;

  if (boardDecided() && (G.ana.marks.length || G.ana.defCells)) {
    if (G.ana.kind === 'bal' && G.ana.marks.length) {
      // Balance picks persist like the Link overlay. Only the user's own
      // stones count them down (place() with byAI=false); AI auto-moves
      // never clear the marks.
      G.ana.busy = false;
      anaMark(null);
    } else {
      G.ana.gen++; G.ana.busy = false;
      if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
      G.ana.autoDefend = false;
      G.ana.marks = []; G.ana.rows = []; G.ana.defCells = null;
      anaMark(null); renderAna(T('anIdle'), true);
    }
  }
  if (S.mode === 'place' || S.mode === 'endgame') {
    paint(); return;
  }

  if (G.ana.autoDefend && !G.ana.busy && !G.over && !boardDecided() &&
      !isAiColor(curColor())) { try { anaDefend(true); } catch (e) {} }
  if (isAiColor(curColor())) aiMove();
}

// Remember micro-operations too (user request):
// localStorage flush timing is up to Chromium; a hard-killed process may not flush and atomicity is not guaranteed.
// So every move also hands the whole micro-state to the host, which writes it with 'temp file + Flush + atomic replace';
// on startup each side reads a copy, the newer ts wins, and either copy being corrupt is safely discarded.
var GAME_TS = 0;
var __stateTmr = null, __stateLast = 0, __statePending = null;

function gameStateObj() {
  return {
    v: 2, ts: Date.now(),
    moves: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
    rule: S.rule, side: S.side, aiB: !!S.aiB, aiW: !!S.aiW, mode: S.mode,
    sett: { nbest: anaIp(), turnMs: S.turnMs, matchMs: S.matchMs, dyn: !!S.dyn }
  };
}
// Throttle: coalesce within 150 ms (write immediately on first / sufficiently spaced calls; at most one frame lost during rapid moves)
function stateSaveSoon(o) {
  __statePending = o;
  if (!HOST) return;
  var now = Date.now(), wait = 150 - (now - __stateLast);
  if (wait <= 0) { stateFlush(); return; }
  if (!__stateTmr) __stateTmr = setTimeout(stateFlush, wait);
}
function stateFlush() {
  if (__stateTmr) { clearTimeout(__stateTmr); __stateTmr = null; }
  if (!__statePending) return;
  var o = __statePending; __statePending = null; __stateLast = Date.now();
  try { tellHost({ type: 'stateSave', data: o }); } catch (e) {}
}
function stateValid(o) {
  if (!o || typeof o !== 'object') return false;
  if (o.v !== undefined && (typeof o.v !== 'number' || o.v > 2)) return false;
  if (!Array.isArray(o.moves) || o.moves.length > 225) return false;
  for (var i = 0; i < o.moves.length; i++) {
    var a = o.moves[i];
    if (!Array.isArray(a) || a.length < 2) return false;
    var x = +a[0], y = +a[1];
    if (!(x >= 0 && x < N && y >= 0 && y < N) || Math.floor(x) !== x || Math.floor(y) !== y) return false;
  }
  return true;
}
function applyGameState(o) {
  if (!stateValid(o)) return false;
  G.board = newBoard(); G.moves = []; G.curve = []; G.heat = []; G.nums = []; G.coach = [];
  o.moves.forEach(function (a) {
    var c = a[2] || ((G.moves.length % 2 === 0) ? 1 : 2);
    var x = +a[0], y = +a[1];
    if (G.board[y][x]) return;
    G.board[y][x] = c;
    G.moves.push({ x: x, y: y, c: c });
  });
  // Restore rule / first move / AI side / place mode together (all part of 'the current game')
  if (o.rule === 0 || o.rule === 1 || o.rule === 2 || o.rule === 5) S.rule = o.rule;
  if (o.side === 1 || o.side === 2) S.side = o.side;
  if (typeof o.aiB === 'boolean') S.aiB = o.aiB;
  if (typeof o.aiW === 'boolean') S.aiW = o.aiW;
  if (!LINK_MODE && typeof o.mode === 'string' &&
      (o.mode === 'play' || o.mode === 'place' || o.mode === 'endgame')) S.mode = o.mode;
  var st = o.sett || {};
  var nb = Math.round(+st.nbest || 0);
  if (nb >= 1 && nb <= 8) S.nbest = nb;
  var tm = +st.turnMs || 0;
  if (tm >= 200 && tm <= 300000) S.turnMs = tm;
  GAME_TS = +o.ts || 0;
  try { if (els.sel_rule) els.sel_rule.value = String(S.rule); } catch (e) {}
  try { if (els.num_nbest) els.num_nbest.value = String(anaIp()); } catch (e) {}
  try { if (els.num_turn) els.num_turn.value = turnSecs(); } catch (e) {}
  try { syncSideUI(); } catch (e) {}
  recomputeOver();
  paint();
  refreshCoach();
  return !!G.moves.length;
}

function persistGame() {
  // The standalone Review and analyze edition does not touch the main program's game archive (otherwise it would overwrite the main / review window's resumable game)
  if (RVA_MODE) return;
  var o = gameStateObj();
  GAME_TS = o.ts;
  try { localStorage.setItem('gbcalc.game.v1', JSON.stringify(o)); } catch (e) {}
  try { stateSaveSoon(o); } catch (e) {}
}

function restoreGame() {
  var o = null;
  try { o = JSON.parse(localStorage.getItem('gbcalc.game.v1') || 'null'); } catch (e) { o = null; }
  if (!o || !o.moves || !o.moves.length) return false;
  return applyGameState(o);
}
window.__gbApplyState = function (o) {
  if (!stateValid(o)) return false;
  if ((+o.ts || 0) < GAME_TS) return false;   // The page already has newer state (the user just placed a stone)
  return applyGameState(o);
};
// Flush immediately on window close / minimize / backgrounding, do not leave a 150 ms tail
try {
  window.addEventListener('pagehide', function () { if (__statePending) stateFlush(); });
  window.addEventListener('beforeunload', function () { if (__statePending) stateFlush(); });
  document.addEventListener('visibilitychange', function () {
    if (document.visibilityState === 'hidden' && __statePending) stateFlush();
  });
} catch (e) {}

function recomputeOver() {
  var over = false;
  for (var i = G.moves.length - 1; i >= 0 && !over; i--) {
    var m = G.moves[i];
    if (winCheck(G.board, m.x, m.y, m.c)) over = true;
  }
  G.over = over;
  return over;
}

var OPEN = null;

function cheb(x, y) { return Math.max(Math.abs(x - 7), Math.abs(y - 7)); }

function tarRegion(n) { return [0, 1, 2, 3, 4][n - 1]; }
function symTransforms(x, y) {
  var cx = x - 7, cy = y - 7;
  return [[cx, cy], [-cx, cy], [cx, -cy], [-cx, -cy],
          [cy, cx], [-cy, cx], [cy, -cx], [-cy, -cx]].map(function (p) {
    return [p[0] + 7, p[1] + 7];
  });
}
function symEquivInSet(p, set) {
  var tr = symTransforms(p[0], p[1]);
  for (var i = 0; i < set.length; i++) {
    for (var j = 0; j < tr.length; j++) {
      if (tr[j][0] === set[i][0] && tr[j][1] === set[i][1]) return true;
    }
  }
  return false;
}
function openActive() { return !!OPEN && !OPEN.finished; }

function openStart() {
  OPEN = null;
  els.btn_ten.hidden = true;
  if (els.btn_balcall) els.btn_balcall.hidden = true;
  els.openBar.hidden = true;
  if (els.swapPop) els.swapPop.hidden = true;

  if (S.mode === 'endgame') return;
  if (S.egLocked) return;

  if (S.rule === 5) OPEN = { kind: 'swap1' };
  else if (S.rule === 6) OPEN = { kind: 'yama', yama: null };
  else if (S.rule === 7) OPEN = { kind: 'tar', tar: null };
  else if (S.rule === 8) OPEN = { kind: 'tara' };
  if (OPEN && OPEN.kind === 'tar' && !G.moves.length) {
    place(7, 7);
    afterMove();
  } else {
    openHint();
  }
}
function openHint() {
  if (!openActive() || RV_MODE) {
    els.openBar.hidden = true;
    if (els.yamaDecl) els.yamaDecl.hidden = true;
    if (els.taraSwap) els.taraSwap.hidden = true;
    return;
  }

  if (OPEN.choice) {
    els.openBar.hidden = true; els.btn_ten.hidden = true;
    if (els.yamaDecl) els.yamaDecl.hidden = true;
    if (els.taraSwap) els.taraSwap.hidden = true;
    return;
  }
  var n = G.moves.length, t = '', en = (S.lang === 'en');
  if (OPEN.kind === 'swap1') {
    t = en ? 'Swap1: waiting for the reply side to decide' : '一手交换：等待对方决定是否换色';
  } else if (OPEN.kind === 'yama') {
    var y = OPEN.yama;
    if (!y || y.phase === 'declare') {
      t = en ? 'Yamaguchi: black declares the number of 5th-move picks (1–10)'
             : '山口：黑方声明第5手打点数（点右侧数字）';
    } else if (y.phase === 'swap') {
      t = en ? 'Yamaguchi: waiting for the swap decision' : '山口：等待换色决定';
    } else if (n === 3) {
      t = en ? 'Yamaguchi: white plays the 4th move anywhere'
             : '山口：白第4手（任意位置，官方无区域限制）';
    } else if (y.phase === 'call' && n >= 4) {
      t = en ? ('Yamaguchi: black names ' + (y.n - y.called.length) + ' more 5th-move pick(s) (' + y.called.length + '/' + y.n + ')')
             : ('山口：黑方叫第5手候选（已叫 ' + y.called.length + '/' + y.n + '，对称点不可重复）');
    } else if (y.phase === 'pick') {
      t = en ? 'Yamaguchi: white picks one of the offered 5th moves'
             : '山口：白方从候选中挑一个作为第5手';
    } else {
      t = en ? 'Yamaguchi: play on' : '山口：正常对局';
    }
  } else if (OPEN.kind === 'tar') {
    if (OPEN.tar && OPEN.tar.phase === 'call10') {
      t = en ? ('Ten-call: pick ' + (10 - OPEN.tar.called.length) + ' more candidate(s)')
             : ('十打：还需叫 ' + (10 - OPEN.tar.called.length) + ' 个候选点（对称点不可重复）');
    } else if (OPEN.tar && OPEN.tar.phase === 'pickCall') {
      t = en ? 'Ten-call: white picks one of the offered 5th moves' : '十打：白方正在挑点';
    } else if (n < 4) {
      var r = tarRegion(n + 1);
      t = en ? ('Taraguchi: move ' + (n + 1) + ' within ' + (r * 2 + 1) + '×' + (r * 2 + 1) + ' of centre')
             : ('塔拉山口：第 ' + (n + 1) + ' 手限天元周围 ' + (r * 2 + 1) + '×' + (r * 2 + 1));
    } else if (n === 4) {
      t = en ? 'Taraguchi: play the 5th stone, or use Ten-call'
             : '塔拉山口：直接下第 5 手（9×9 内），或点「十打」';
    }
  } else if (OPEN.kind === 'tara') {
    if (OPEN.phase === 'swapask') {
      t = en ? 'Tarannikov: swap sides now?' : '塔拉尼科夫：是否换手？（每手后均有此权）';
    } else if (n < 5) {
      var r2 = tarRegion(n + 1);
      t = en ? ('Tarannikov: move ' + (n + 1) + ' within ' + (r2 * 2 + 1) + '×' + (r2 * 2 + 1) + ' of centre')
             : ('塔拉尼科夫：第 ' + (n + 1) + ' 手限天元周围 ' + (r2 * 2 + 1) + '×' + (r2 * 2 + 1));
    } else if (n === 5) {
      t = en ? 'Tarannikov: white plays the 5th move, last swap option follows'
             : '塔拉尼科夫：白下第 5 手（9×9 内），之后仍有最后一次换手机会';
    }
  }

  var declOn = !!(OPEN.kind === 'yama' && OPEN.yama && OPEN.yama.phase === 'declare');

  var swapOn = !!(OPEN.kind === 'tara' && OPEN.phase === 'swapask' && S.mode === 'pve' &&
                  ((curColor() === 1) ? !S.aiB : !S.aiW));
  if (els.yamaDecl) els.yamaDecl.hidden = !declOn;
  if (els.taraSwap) els.taraSwap.hidden = !swapOn;

  var cp = openCallPhase();
  var balOk = !!(cp && cp.mode === 'call' && cp.cap - cp.set.called.length > 0);
  if (els.btn_balcall) els.btn_balcall.hidden = !balOk;
  if (cp && cp.set.balBusy) t = T('balCallBusy');
  els.openHint.textContent = t;
  els.openBar.hidden = !t;
  els.btn_ten.hidden = !(OPEN.kind === 'tar' && n === 4 && !(OPEN.tar && OPEN.tar.phase));
}

function openStep() {
  if (!openActive()) return false;
  var n = G.moves.length;
  if (OPEN.kind === 'swap1') {
    if (n === 1 && !OPEN.done) { showSwapChoice(); return true; }
    OPEN.finished = true; openHint(); return false;
  }

  if (OPEN.kind === 'yama') {
    var y = OPEN.yama;
    if (n < 3) { openHint(); return true; }
    if (!y) { OPEN.yama = { phase: 'declare', n: 0, called: [] }; openHint(); return true; }
    if (y.phase === 'declare') { openHint(); return true; }
    if (y.phase === 'swap') { openHint(); return true; }
    if (!OPEN.done) { showSwapChoice(); return true; }
    if (n === 3) { y.phase = 'call'; openHint(); return true; }
    if (n === 4) {
      if (y.phase === 'pick' && !OPEN.picked && aiShouldPickCall()) { aiPickCall(); return true; }
      openHint(); return true;
    }
    if (n >= 5) { y.phase = 'done'; OPEN.finished = true; openHint(); return false; }
    openHint(); return true;
  }
  if (OPEN.kind === 'tar') {
    if (OPEN.tar && OPEN.tar.phase === 'call10') { openHint(); return true; }
    if (n >= 6) { OPEN.finished = true; openHint(); return false; }

    if (n === 4 && OPEN.tar && OPEN.tar.phase === 'pickCall') {
      if (aiShouldPickCall()) { aiPickCall(); return true; }
      openHint(); return true;
    }
    if (n === 5 && !OPEN.done) { showSwapChoice(); return true; }
    if (n === 5 && OPEN.done) { OPEN.finished = true; openHint(); return false; }
    openHint(); return true;
  }

  if (OPEN.kind === 'tara') {
    if (n >= 6) { OPEN.finished = true; openHint(); return false; }
    if (n <= 5 && OPEN.askedN !== n) {
      OPEN.askedN = n; OPEN.phase = 'swapask';
      askTaraSwap(); return true;
    }
    openHint(); return true;
  }
  return false;
}

function openForbid(x, y) {
  if (!openActive()) return false;
  var n = G.moves.length + 1;
  if (OPEN.kind === 'tar' || OPEN.kind === 'tara') {
    if (n > 5) return false;
    return cheb(x, y) > tarRegion(n);
  }
  if (OPEN.kind === 'yama') {
    if (n > 3) return false;
    return cheb(x, y) > tarRegion(n);
  }
  return false;
}

function showSwapChoice() {
  OPEN.choice = true;
  if (RV_MODE || S.mode !== 'pve') {
    chooseSwapSide((curColor() === 1) ? 'b' : 'w', true);
    return;
  }
  els.swapPop.hidden = false;
  openHint(); paint();
}

function chooseSwapSide(side, silent) {

  setAiSides(side !== 'b', side !== 'w');
  syncSideUI(); save();
  if (els.swapPop) els.swapPop.hidden = true;
  OPEN.choice = false;
  OPEN.done = true;
  openStep();
  refreshUI();
  if (!silent) paint();
  refreshCoach();
  maybeAi();
}

function aiShouldPickCall() {
  return S.mode === 'pve' && !!S.aiW;
}
async function aiPickCall() {
  var set = (OPEN.kind === 'tar') ? OPEN.tar : OPEN.yama;
  var pts = set.called.slice();
  if (!pts.length) { OPEN.finished = true; return; }
  var pick = pts[0], bestV = null;
  for (var i = 0; i < pts.length; i++) {

    var b2 = G.board.map(function (row) { return row.slice(); });
    b2[pts[i][1]][pts[i][0]] = curColor();
    var r = null;

    try { r = await analyze(Math.max(400, Math.min(900, S.turnMs)), 1, 'sub', 3 - curColor(), T('tagTen'), { board: b2 }); } catch (e) {}
    var cs = (r && r.candidates) || [];
    var v = cs.length ? evalNum(cs[0].eval) : 0;

    if (bestV === null || v > bestV) { bestV = v; pick = pts[i]; }
  }
  OPEN.picked = true;
  set.phase = 'done';
  place(pick[0], pick[1]);
  afterMove();
}
function startTenCall() {
  OPEN.tar = { phase: 'call10', called: [] };
  openHint(); paint();
}

function openToggleCall(set, cap, x, y) {
  var i, found = -1;
  for (i = 0; i < set.called.length; i++) {
    if (set.called[i][0] === x && set.called[i][1] === y) { found = i; break; }
  }
  if (found >= 0) { set.called.splice(found, 1); }
  else if (set.called.length >= cap) { return; }
  else if (symEquivInSet([x, y], set.called)) { return; }
  else if (renjuRule() && curColor() === 1 && forbiddenAt(x, y)) { return; }
  else { set.called.push([x, y]); }
  if (set.called.length >= cap) { set.phase = 'pick'; openStep(); }
  openHint(); paint();
}

function pickCallAt(set, x, y) {
  for (var i = 0; i < set.called.length; i++) {
    if (set.called[i][0] === x && set.called[i][1] === y) {
      set.phase = 'done'; OPEN.picked = true;
      place(x, y);
      afterMove();
      return;
    }
  }
}

function openCallPhase() {
  if (!openActive()) return null;
  if (OPEN.kind === 'tar' && OPEN.tar) {
    if (OPEN.tar.phase === 'call10') return { set: OPEN.tar, cap: 10, mode: 'call' };
    if (OPEN.tar.phase === 'pickCall') return { set: OPEN.tar, mode: 'pick' };
  }
  if (OPEN.kind === 'yama' && OPEN.yama) {
    if (OPEN.yama.phase === 'call' && G.moves.length >= 4)
      return { set: OPEN.yama, cap: OPEN.yama.n, mode: 'call' };
    if (OPEN.yama.phase === 'pick') return { set: OPEN.yama, mode: 'pick' };
  }
  return null;
}

function declareYamaN(k) {
  if (!openActive() || OPEN.kind !== 'yama' || !OPEN.yama || OPEN.yama.phase !== 'declare') return;
  OPEN.yama.n = Math.max(1, Math.min(10, k));
  OPEN.yama.phase = 'swap';
  openHint();
  showSwapChoice();
}

function askTaraSwap() {
  if (S.mode !== 'pve' || (!S.aiB && !S.aiW)) { OPEN.phase = null; openHint(); return; }
  var turn = curColor();
  var aiTurn = (turn === 1) ? !!S.aiB : !!S.aiW;
  openHint(); paint();
  if (!aiTurn) return;
  analyze(800, 1, 'sub', turn, T('tagTara')).then(function (r) {
    if (!openActive() || OPEN.phase !== 'swapask') return;
    var cs = (r && r.candidates) || [];
    var v = cs.length ? evalNum(cs[0].eval) : 0;
    if (v < -200) { doTaraSwap(true); return; }
    OPEN.phase = null; openHint(); refreshUI(); maybeAi();
  }).catch(function () {
    if (!openActive() || OPEN.phase !== 'swapask') return;
    OPEN.phase = null; openHint(); refreshUI(); maybeAi();
  });
}

function doTaraSwap(byAi) {
  if (S.mode === 'pve') { setAiSides(!S.aiB, !S.aiW); syncSideUI(); save(); }
  OPEN.phase = null;
  toast(byAi ? T('taraSwapAi') : T('taraSwapped'));
  refreshUI(); openHint(); paint();
  maybeAi();
}

async function balCallTen() {
  if (!openActive()) return;
  var cp = openCallPhase();
  if (!cp || cp.mode !== 'call' || cp.set.balBusy) return;
  var need = cp.cap - cp.set.called.length;
  if (need <= 0) return;
  var t = cp.set, turnMs = Math.max(2000, S.turnMs || 2000);
  t.balBusy = true;
  openHint(); paint();
  try {
    var balBoard = G.board.map(function (r) { return r.slice(); });
    var balSide = curColor();
    if (!G.moves.length) {
      var c0 = (N - 1) >> 1;
      if (!balBoard[c0][c0]) { balBoard[c0][c0] = 1; balSide = 2; }
    }
    var j = await apiBalance({
      board: balBoard, moveList: [], n: Math.max(1, Math.ceil(need / 2)),
      mode: 'two', rule: engineRule(),
      turnMs: turnMs, lane: 'main', cid: 'calc-baltar-' + G.moves.length, side: balSide,
    }, need * turnMs + 30000);
    if (!openActive() || openCallPhase() === null || openCallPhase().set !== t) return;
    if (j && j.swap) { toast(T('balSwapNow')); return; }
    var pts = (j && j.moves) || [];
    var added = 0, names = [];
    for (var i = 0; i < pts.length && t.called.length < cp.cap; i++) {
      var p = pts[i];
      if (!G.board[p[1]] || G.board[p[1]][p[0]]) continue;
      if (symEquivInSet(p, t.called)) continue;
      if (renjuRule() && curColor() === 1 && forbiddenAt(p[0], p[1])) continue;
      t.called.push([p[0], p[1]]);
      names.push(coordName(p[0], p[1]));
      added++;
    }
    if (t.called.length >= cp.cap) { t.phase = 'pick'; openStep(); }
    toast(T('balCallDone').replace('{n}', String(added))
          .replace('{list}', names.join(', ') || '—'));
  } catch (e) {
    if (openActive() && openCallPhase() && openCallPhase().set === t)
      toast(T('balCallFail') + (e && e.message ? e.message : 'unknown'));
  } finally {
    if (OPEN && t) { t.balBusy = false; openHint(); paint(); }
  }
}

function syncSideUI() {
  var map = { b: !!S.aiB, w: !!S.aiW };
  [].forEach.call(els.seg_side.querySelectorAll('button'), function (b) {
    var key = b.getAttribute('data-ai');
    b.classList.toggle('on', !!map[key]);
    b.setAttribute('aria-pressed', map[key] ? 'true' : 'false');
  });
}

var LIVE_LANES = {};
function onEngineLive(d) {
  if (!d || !d.lane) return;
  // The board may already have changed while the host still has a few leftover ticks from the last search -
  // those frames belong to the old position and must never be written into the new position's lane (or the dashboard stays stuck on the old eval after a move).
  if (d.searching !== false && d.lane === 'main' && LIVE_AN.on && LIVE_AN.cid && d.cid && d.cid !== LIVE_AN.cid)
    return;
  if (d.searching === false) {

    if (!(LIVE_AN.on && d.lane === 'main')) delete LIVE_LANES[d.lane];
    paintLiveDash(); return;
  }
  LIVE_LANES[d.lane] = {
    t0: d.t0 || Date.now(), speed: +d.speed || 0, nodes: +d.nodes || 0,
    depth: +d.depth || 0, eval: d.eval || '', tag: d.tag || '', best: d.best || null,
    side: +d.side || 0, cid: d.cid || '',
  };

  if (!RV_MODE && G.ana.busy && G.ana.kind === 'calc' && d.lane === 'main' &&
      d.pvs && d.pvs.length && d.pvs[0] && d.pvs[0].x != null) {
    var ap0 = d.pvs[0];
    G.ana.marks = [{ x: ap0.x, y: ap0.y, badge: '1', label: fmtEval(ap0.eval), tier: 0 }];
    G.ana.rows = [{ i: 0, badge: '1', coord: coordName(ap0.x, ap0.y), eval: fmtEval(ap0.eval), pv: pvText(ap0.line) }];
    paint();
  }
  paintLiveDash();
}
function liveAgg() {
  var keys = Object.keys(LIVE_LANES);
  if (!keys.length) return null;
  var a = { speed: 0, nodes: 0, depth: 0, t0: Infinity, tag: '', n: 0 };
  for (var i = 0; i < keys.length; i++) {
    var L = LIVE_LANES[keys[i]];
    a.speed += L.speed || 0; a.nodes += L.nodes || 0; a.n++;
    if ((L.depth || 0) > a.depth) a.depth = L.depth || 0;
    if ((L.t0 || Infinity) < a.t0) a.t0 = L.t0;
    if (!a.tag && L.tag) a.tag = L.tag;
  }
  return a;
}

function fmtSpeed(nps) {
  if (!nps || nps < 0) return '-';
  if (nps >= 1e7) return (nps / 1e6).toFixed(3) + ' M';
  return String(Math.round(nps));
}
function fmtNodes(n) { return fmtSpeed(n); }

// After a move, Analyze often did not re-evaluate and the dashboard stuck on the previous move's eval / time:
// the old dashboard refreshed only when the engine emitted a tick, and the host emitted a tick only on an INFO line -
// a deep-search iteration could take tens of seconds with no new INFO, making the UI look completely dead; the old code also never cleared
// the previous move's lane, so it kept showing old score / time until the new job's first tick.
// Three fixes here: (1) clear the dashboard when the position changes; (2) the analysis session runs its own 400 ms clock (only updates elapsed time,
// does not fake depth / nodes); (3) watchdog auto-resumes when the AI turn / engine being occupied leaves analysis silently stopped.
var LIVE_DASH_TMR = 0;
var LIVE_DASH_MS = 400;

function liveDashReset() {
  if (RV_MODE) return;
  delete LIVE_LANES.main;
  if (els.st_depth) els.st_depth.textContent = '-';
  if (els.st_speed) els.st_speed.textContent = '-';
  if (els.st_nodes) els.st_nodes.textContent = '-';
  if (els.st_time) els.st_time.textContent = '0.0 s';
  if (els.st_eval) els.st_eval.textContent = '-';
  if (els.st_best) els.st_best.textContent = '-';
}

function liveDashClockStart() {
  if (LIVE_DASH_TMR) return;
  LIVE_DASH_TMR = setInterval(liveDashClockTick, LIVE_DASH_MS);
}
function liveDashClockStop() {
  if (LIVE_DASH_TMR) { clearInterval(LIVE_DASH_TMR); LIVE_DASH_TMR = 0; }
}
function liveDashClockTick() {
  if (!LIVE_AN.on) { liveDashClockStop(); return; }
  if (RV_MODE) return;
  var L = LIVE_LANES.main;
  var t0 = LIVE_AN.t0 || (L && L.t0) || 0;
  // As long as this round's search is running, elapsed time ticks by the second - including silent depth iterations - so the user no longer feels 'stuck'.
  if (LIVE_AN.handle && t0 && els.st_time)
    els.st_time.textContent = ((Date.now() - t0) / 1000).toFixed(1) + ' s';
  // Watchdog: after the AI turn ends / the engine was occupied by another task, it used to silently stop; this resumes automatically.
  if (!LIVE_AN.handle && !LIVE_AN.timer && !LIVE_AN.frozen && !LIVE_AN.mate &&
      !G.busy && !(G.ana.busy && G.ana.kind !== 'live') && liveAnaWanted())
    liveAnaStart();
}

function paintLiveDash() {
  if (RV_MODE) return;
  var a = liveAgg();
  if (!a) {
    // The new position's first tick has not arrived: clear old numbers, never leave the previous move's eval on screen
    if (LIVE_AN.on) liveDashReset();
    return;
  }
  if (a.depth) els.st_depth.textContent = String(a.depth);
  els.st_speed.textContent = fmtSpeed(a.speed);
  els.st_nodes.textContent = fmtNodes(a.nodes);

  // Eval score / best point must follow the main lane (the old code never wrote these two cells, so after analysis started it stayed on the previous AI move's score)
  var L = LIVE_LANES.main;
  if (L) {
    if (els.st_best) els.st_best.textContent = L.best ? coordName(L.best[0], L.best[1]) : '-';
    dashEvalSet(L.eval, L.side || 0);
  }

  // While analysis is on, use the session start (accumulates across engine restarts, reset on a move); otherwise use the lane's start.
  var tShow = (LIVE_AN.on && LIVE_AN.t0) ? LIVE_AN.t0 : (a.t0 || 0);
  if (!tShow) tShow = Date.now();
  els.st_time.textContent = ((Date.now() - tShow) / 1000).toFixed(1) + ' s';

  if (linkSessionOn()) {
    tellHost({ type: 'linkStats',
      depth: els.st_depth.textContent, speed: els.st_speed.textContent,
      nodes: els.st_nodes.textContent, time: els.st_time.textContent,
      eval: els.st_eval.textContent, best: els.st_best.textContent });
  }
}

var ENG_MSG_MAX = 60;
function engMsgAdd(msg) {
  var box = els.st_line;
  if (!box || msg == null) return;
  msg = String(msg);
  if (!msg) return;
  var last = box.lastElementChild;
  if (last && last.textContent === msg) return;
  var wrap = box.parentNode;
  var atBottom = true;
  if (wrap) atBottom = (wrap.scrollHeight - wrap.scrollTop - wrap.clientHeight < 28);
  var d = document.createElement('div');
  d.className = 'em-line';
  d.textContent = msg;
  box.appendChild(d);
  while (box.children.length > ENG_MSG_MAX) box.removeChild(box.firstElementChild);
  if (wrap && wrap.classList && wrap.classList.contains('eng-msg') && atBottom)
    wrap.scrollTop = wrap.scrollHeight;
}
function engMsgClear() { if (els.st_line) els.st_line.innerHTML = ''; }

var PV_HOVER = null, PV_SIDE = 0, PV_PREVIEW = null;
var PV_RENDER = [], PV_KEY = '', PV_TMR = 0, PV_LAST = 0, PV_PENDING = null;
var PV_MIN_MS = 260;

function pvPreviewClear() { PV_PREVIEW = null; }

function pvMarkSel(box) {
  var kids = box.querySelectorAll('.pv-mv');
  for (var i = 0; i < kids.length; i++) kids[i].classList.remove('sel');
  if (!PV_PREVIEW || !PV_PREVIEW.moves.length) return;
  var k = PV_PREVIEW.moves.length - 1;
  var last = PV_PREVIEW.moves[k], el = kids[k];
  if (el && +el.getAttribute('data-x') === last[0] && +el.getAttribute('data-y') === last[1])
    el.classList.add('sel');
}

function pvDrawNow() {
  var box = els.pvBox;
  if (!box) return;
  PV_RENDER = PV_PENDING || [];
  PV_KEY = PV_RENDER.map(function (p) { return p[0] + ',' + p[1]; }).join(' ');
  if (!PV_RENDER.length) {
    box.hidden = true; box.innerHTML = ''; PV_RENDER = [];
    return;
  }
  box.hidden = false;
  box.innerHTML = PV_RENDER.map(function (p, i) {
    return '<span class="pv-mv' + (i === 0 ? ' best' : '') + '" data-x="' + p[0] + '" data-y="' + p[1] +
           '" data-i="' + i + '" data-seq="' + (i + 1) + '">' + escHtml(coordName(p[0], p[1])) + '</span>';
  }).join('');
  pvMarkSel(box);
  bindPvBox(box);
  if (PV_HOVER) {
    var hj = -1;
    for (var hk = 0; hk < PV_RENDER.length; hk++)
      if (PV_RENDER[hk][0] === PV_HOVER.x && PV_RENDER[hk][1] === PV_HOVER.y) { hj = hk; break; }
    if (hj < 0) { PV_HOVER = null; paint(); }
    else if (hj !== PV_HOVER.i) { PV_HOVER.i = hj; PV_HOVER.seq = hj + 1; paint(); }
  }
  var wrap = box.parentNode;
  if (wrap && wrap.classList && wrap.classList.contains('eng-msg') &&
      wrap.scrollHeight - wrap.scrollTop - wrap.clientHeight < 28)
    wrap.scrollTop = wrap.scrollHeight;
}

function bindPvBox(box) {
  if (box.__pvBound) return;
  box.__pvBound = 1;
  box.addEventListener('mouseover', function (e) {
    var t = e.target && e.target.closest ? e.target.closest('.pv-mv') : null;
    if (!t) return;
    PV_HOVER = { i: +t.getAttribute('data-i'), x: +t.getAttribute('data-x'), y: +t.getAttribute('data-y'), seq: +t.getAttribute('data-seq') };
    paint();
  });
  box.addEventListener('mouseout', function (e) {
    var t = e.target && e.target.closest ? e.target.closest('.pv-mv') : null;
    if (!t) return;
    PV_HOVER = null;
    paint();
  });
  box.addEventListener('click', function (e) {
    var t = e.target && e.target.closest ? e.target.closest('.pv-mv') : null;
    if (!t) return;
    var i = +t.getAttribute('data-i');
    var p = PV_RENDER[i];
    if (!p) return;
    var same = PV_PREVIEW && PV_PREVIEW.moves.length === i + 1 &&
               PV_PREVIEW.moves[i][0] === p[0] && PV_PREVIEW.moves[i][1] === p[1];
    if (same) {
      PV_PREVIEW = null;
    } else {
      PV_PREVIEW = {
        moves: PV_RENDER.slice(0, i + 1).map(function (q) { return [q[0], q[1]]; }),
        side: (PV_SIDE === 1 || PV_SIDE === 2) ? PV_SIDE : curColor(),
      };
    }
    pvMarkSel(box);
    paint();
  });
}

function setPvLine(line, side) {
  if (side === 1 || side === 2) PV_SIDE = side;
  var arr = (line || []).slice(0, 30).map(function (p) { return [p[0] | 0, p[1] | 0]; });
  PV_PENDING = arr;
  var box = els.pvBox;
  if (!box) return;
  if (!arr.length) {
    if (PV_TMR) { clearTimeout(PV_TMR); PV_TMR = 0; }
    PV_LAST = Date.now();
    var hadPv = !!PV_PREVIEW, hadHover = !!PV_HOVER;
    PV_HOVER = null;
    pvPreviewClear();
    pvDrawNow();
    if (hadPv || hadHover) paint();
    return;
  }
  var key = arr.map(function (p) { return p[0] + ',' + p[1]; }).join(' ');
  if (key === PV_KEY && !box.hidden) return;
  var wait = PV_MIN_MS - (Date.now() - PV_LAST);
  if (wait <= 0) {
    PV_LAST = Date.now();
    pvDrawNow();
  } else if (!PV_TMR) {
    PV_TMR = setTimeout(function () { PV_TMR = 0; PV_LAST = Date.now(); pvDrawNow(); }, wait);
  }
}

function evalBlack(c0) {
  var v = evalNum(c0 && c0.eval);
  if (!isFinite(v)) return null;
  return (c0.side === 2) ? -v : v;
}
function scoreTxt(v) {
  if (v == null || !isFinite(v)) return '-';
  if (Math.abs(v) > RAPFI_EVAL_MAX)
    return fmtMatePly(v > 0 ? '+' : '-', RAPFI_MATE - Math.abs(v));
  return (v > 0 ? '+' : '') + Math.round(v);
}
function scoreWin(v) {
  if (v == null || !isFinite(v)) return null;
  if (Math.abs(v) > RAPFI_EVAL_MAX) return v > 0 ? 1 : 0;
  return 1 / (1 + Math.exp(-v / 200));
}

function evalViewColor(sideMove) {
  if (aiVsAi()) return (sideMove === 1 || sideMove === 2) ? sideMove : curColor();
  if (!!S.aiB === !!S.aiW) return 0;
  return S.aiB ? 1 : 2;
}
function evalToView(ev, sideMove, c) {
  var b = evalBlack({ eval: ev, side: sideMove });
  if (b == null || !isFinite(b)) return null;
  return (c === 2) ? -b : b;
}
function dashEvalSet(ev, sideMove) {
  if (!els.st_eval) return;
  var c = evalViewColor(sideMove);
  var v = evalToView(ev, sideMove, c);
  els.st_eval.textContent = (v == null) ? '-' : scoreTxt(v);
  if (els.t_eval) {
    var suf = (c === 1) ? '·黑' : (c === 2 ? '·白' : '');
    if (S.lang === 'en') suf = (c === 1) ? ' ·B' : (c === 2 ? ' ·W' : '');
    els.t_eval.textContent = T('eval') + suf;
    var who = aiVsAi() ? '行棋方' : 'AI';
    els.t_eval.title = (c === 0) ? '' : (who + '执' + (c === 1 ? '黑' : '白') + '（正值 = 该方有利）');
  }
}
function dashEvalRefresh() {
  var st = G.lastStat;
  if (st && st.eval != null) dashEvalSet(st.eval, st.side);
  else dashEvalSet(null, 0);
}

function setStat(c0, msg) {
  if (c0) {
    els.st_depth.textContent = c0.depth != null ? c0.depth : '-';

    els.st_speed.textContent = c0.speed != null ? fmtSpeed(+c0.speed) : '-';
    els.st_nodes.textContent = c0.nodes != null ? fmtNodes(+c0.nodes) : '-';

    els.st_time.textContent = (c0.timeMs != null)
      ? (c0.timeMs / 1000).toFixed(3) + ' s' : '-';
    dashEvalSet(c0.eval, c0.side);
    els.st_best.textContent = (c0.x != null) ? coordName(c0.x, c0.y) : '-';
    setPvLine(c0.line || [], (c0.side === 1 || c0.side === 2) ? c0.side : 0);

    if (linkSessionOn()) {
      tellHost({ type: 'linkStats',
        depth: els.st_depth.textContent, speed: els.st_speed.textContent,
        nodes: els.st_nodes.textContent, time: els.st_time.textContent,
        eval: els.st_eval.textContent, best: els.st_best.textContent });
    }
  } else {
    engMsgAdd(msg);
  }
}

function setTurnPill(txt) { if (els.turnPill) els.turnPill.textContent = txt || ''; }

function refreshUI() {

  if (els.btn_link) els.btn_link.textContent = (S.lang === 'en') ? 'Link' : '连线';
  if (els.btn_vis) els.btn_vis.textContent = (S.lang === 'en') ? 'Image' : '识图';
  setLangBtn();
  try { bgThinkHintSync(); } catch (eBH) {}

  if (RV_MODE) { refreshRvUI(); return; }
  // keep the setup card in step with S even when the mode was changed from another window
  // (a stale Play / Place highlight made the board look like it was in the wrong mode)
  try { syncSetSetup(); } catch (eSU) {}
  var c = curColor();
  if (G.review) {
    setTurnPill(G.review.kind === 'recite' ? T('recite') : T('replay'));
  } else if (S.paused) {
    setTurnPill(T('paused'));
  } else if (G.over) {
    setTurnPill(T('over'));
  } else if (S.mode === 'place') {
    setTurnPill((c === 1 ? T('turnBlack') : T('turnWhite')) + ' · ' + T('modePlace'));
  } else if (S.mode === 'endgame') {

    var egTxt = S.egSeq ? T('egSeq')
      : T('egFreeOn').replace('{c}', S.egColor === 1 ? T('egB') : T('egW'));
    setTurnPill((c === 1 ? T('turnBlack') : T('turnWhite')) + ' · ' + T('modeEndgame') +
                ' · ' + egTxt);
  } else {

    var colorName = (c === 1 ? T('fwdBlack') : T('fwdWhite'));
    if (aiVsAi()) setTurnPill(T('turnAiBoth').replace('{c}', colorName));
    else if (humanBoth()) setTurnPill(T('turnYouBoth').replace('{c}', colorName));
    else setTurnPill(isAiColor(c) ? (G.engineOffline ? T('offlinePill') : T('thinking')) : T('turnYou'));
  }

  var aiRunning = G.busy || (!S.paused && !G.over && !G.review &&
                             S.mode === 'pve' && isAiColor(curColor()));
  els.btn_pause.textContent = (S.paused || !aiRunning) ? '▶' : '❚❚';

  els.btn_pause.title = S.paused
    ? (aiVsAi() ? T('spResume') : T('resume'))
    : (aiVsAi() ? T('spPause') : (aiRunning ? T('pause') : T('assistHint')));

  els.btn_pause.disabled = (S.mode === 'place' || S.mode === 'endgame');

  if (els.btn_live) liveAnaUI();

  if (els.sideHint) {
    els.sideHint.textContent = aiVsAi()
      ? (S.mode === 'pve' ? T('sideHintBoth') : T('sideHintBothPlace'))
      : humanBoth() ? T('sideHintNone')
      : (S.aiB ? T('sideHintB') : T('sideHintW'));
  }

  if (els.egBar) {
    var egOn = (S.mode === 'endgame');
    els.egBar.hidden = !egOn;
    if (egOn) {

      els.btn_eg_ok.textContent = S.egLocked ? T('egOkOn') : T('egOk');
      els.btn_eg_ok.classList.toggle('eg-ok', !!S.egLocked);
      els.btn_eg_seq.classList.toggle('eg-on', !!S.egSeq);
      els.btn_eg_free.classList.toggle('eg-on', !S.egSeq);
      if (els.egKeys) els.egKeys.hidden = !!S.egSeq;
      els.btn_eg_b.classList.toggle('sel-b', !S.egSeq && S.egColor === 1);
      els.btn_eg_w.classList.toggle('sel-w', !S.egSeq && S.egColor === 2);
    }
  }

  els.btn_reset.textContent = T('reset');

  if (els.chk_coach) els.chk_coach.disabled = aiVsAi();
  if (els.heatLegend) els.heatLegend.hidden = !(S.coach && !aiVsAi() && S.mode !== 'place' && S.mode !== 'endgame');

  if (els.sel_rule) {
    [].forEach.call(els.sel_rule.querySelectorAll('option'), function (o) {
      if (o.value === '5' || o.value === '6' || o.value === '7') o.disabled = (S.mode === 'endgame');
    });
  }
  els.btn_prev.disabled = openActive() || G.moves.length === 0;
  els.btn_next.disabled = openActive() || !G.redo.length;

  syncCodeUI();
  drawCurve();
  bgThinkKick(200);
}

// Finer curve axis changes, with dynamic vertical units (user request):
// the old version had only coarse 10/20/50/100... steps; now auto-select a 'readable' step from the peak (1/2/2.5/5/10 x 10^n),
// aiming for 4-6 divisions with 50% shrink hysteresis so small peak jitters do not make the axis flip back and forth.
var CURVE_RANGE_LAST = null;
function niceCurveScale(peak) {
  if (!isFinite(peak) || peak <= 0) return { range: 10, step: 2 };
  var target = peak / 6;
  var p10 = Math.pow(10, Math.floor(Math.log(target) / Math.LN10));
  var m = target / p10;
  var base = m <= 1 ? 1 : m <= 2 ? 2 : m <= 2.5 ? 2.5 : m <= 5 ? 5 : 10;
  var step = base * p10;
  if (step < 1) step = 1;
  step = Math.round(step * 100) / 100;
  var range = Math.ceil(peak / step) * step;
  if (range < 10) { range = 10; step = 2; }
  return { range: range, step: step };
}

function cvLabel(v) {
  var s = (Math.abs(v) >= 10000) ? (v / 1000).toFixed(0) + 'k' : String(v);
  return (v > 0 ? '+' : '') + s;
}
function drawCurveNow() {
  var cv = els.curve, scroll = els.curveScroll, ax = els.curveAxis;
  if (!cv || !scroll || !ax) return;
  var dpr = window.devicePixelRatio || 1;

  var rootFs = parseFloat(getComputedStyle(document.documentElement).fontSize) || 16;
  var H = Math.round(16 * rootFs);
  var padT = 10, padB = 18;
  var y0 = padT, y1 = H - padB;

  var peak = 0;
  G.curve.forEach(function (p) {
    var vb = Math.abs(p.b || 0), vw = Math.abs(p.w || 0);
    if (vb > RAPFI_EVAL_MAX || vw > RAPFI_EVAL_MAX) return;
    peak = Math.max(peak, vb, vw);
  });
  var nr = niceCurveScale(peak);
  if (CURVE_RANGE_LAST && peak <= CURVE_RANGE_LAST.range && peak >= CURVE_RANGE_LAST.range * 0.5)
    nr = CURVE_RANGE_LAST;
  CURVE_RANGE_LAST = nr;
  var RANGE = nr.range, STEP = nr.step;
  var NTICKS = Math.max(1, Math.round(RANGE / STEP));
  function yOf(v) {

    if (Math.abs(v) > RAPFI_EVAL_MAX) {
      var d = Math.max(0, Math.min(1,
        (Math.abs(v) - RAPFI_EVAL_MAX) / (RAPFI_MATE - RAPFI_EVAL_MAX)));
      var band = 0.08 * (1 - d);
      return y0 + (y1 - y0) * ((v > 0) ? band : (1 - band));
    }
    var t = (RANGE - v) / (2 * RANGE);
    return y0 + (y1 - y0) * Math.max(0, Math.min(1, t));
  }

  var AXW = (RANGE >= 1000) ? 36 : 30;

  ax.style.width = AXW + 'px';
  ax.style.height = H + 'px';
  ax.width = Math.round(AXW * dpr);
  ax.height = Math.round(H * dpr);
  var ac = ax.getContext('2d');
  ac.setTransform(1, 0, 0, 1, 0, 0);
  ac.clearRect(0, 0, ax.width, ax.height);
  ac.scale(dpr, dpr);
  ac.font = '9px sans-serif';
  ac.textBaseline = 'middle';
  ac.textAlign = 'right';
  for (var gi = -NTICKS; gi <= NTICKS; gi++) {
    var g = gi * STEP;
    if (Math.abs(g) < 1e-9) g = 0;
    var gy = yOf(g);
    ac.strokeStyle = (g === 0) ? css('--sub') : css('--border');
    ac.lineWidth = (g === 0) ? 1.4 : 1;
    ac.beginPath(); ac.moveTo(AXW - 6, gy); ac.lineTo(AXW, gy); ac.stroke();
    ac.fillStyle = css('--sub');
    ac.fillText((g > 0 ? '+' : '') + Math.round(g * 100) / 100, AXW - 8, gy);
  }

  var availW = Math.max(160, scroll.clientWidth - 2);
  var step = 18;

  var maxPly = 0;
  G.curve.forEach(function (p) { maxPly = Math.max(maxPly, p.i || 0); });
  var need = 16 + Math.max(0, maxPly) * step + 16;
  var w = Math.max(availW, need);
  var padL = 6, padR = 14;
  var x0 = padL, x1 = w - padR;
  cv.style.width = w + 'px';
  cv.style.height = H + 'px';
  cv.width = Math.round(w * dpr);
  cv.height = Math.round(H * dpr);
  var ctx = cv.getContext('2d');
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);

  ctx.lineWidth = 1;
  for (var gi2 = -NTICKS; gi2 <= NTICKS; gi2++) {
    var g2 = gi2 * STEP;
    if (Math.abs(g2) < 1e-9) g2 = 0;
    var gy2 = yOf(g2);
    ctx.strokeStyle = (g2 === 0) ? css('--sub') : css('--border');
    ctx.lineWidth = (g2 === 0) ? 1.4 : 1;
    ctx.beginPath(); ctx.moveTo(x0, gy2); ctx.lineTo(x1, gy2); ctx.stroke();
  }

  CURVE_GEO = { x0: x0, x1: x1, maxPly: maxPly, H: H, w: w };
  if (G.curve.length < 1) {
    ctx.fillStyle = css('--sub');
    ctx.font = '9px sans-serif';
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    ctx.fillText(T('curve'), x0 + 8, (y0 + y1) / 2);
    drawCurveInfo(true);
    return;
  }

  (function drawPlyAxis() {
    if (maxPly <= 0 || x1 <= x0) return;
    var pxPerPly = (x1 - x0) / maxPly;
    var plyStep = 1;
    [1, 2, 5, 10, 20, 25, 50].some(function (s) { plyStep = s; return pxPerPly * s >= 22; });
    ctx.font = '9px sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'top';
    function plyTick(p) {
      var tx = x0 + (x1 - x0) * (p / maxPly);
      ctx.strokeStyle = css('--border');
      ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(tx, y1); ctx.lineTo(tx, y1 + 3); ctx.stroke();
      var s = String(p);
      var tw = ctx.measureText(s).width;
      var cx = Math.max(tw / 2 + 1, Math.min(w - tw / 2 - 1, tx));
      ctx.fillStyle = css('--sub');
      ctx.fillText(s, cx, y1 + 4);
    }
    var lastP = 0;
    for (var pp = 1; pp <= maxPly; pp += plyStep) { plyTick(pp); lastP = pp; }
    if (maxPly !== lastP && (maxPly - lastP) * pxPerPly >= 12) plyTick(maxPly);
  })();

  function plot(key, color) {
    var pts = [];
    G.curve.forEach(function (p) {
      var v = p[key];
      if (typeof v !== 'number' || !isFinite(v)) return;
      pts.push({
        x: x0 + (x1 - x0) * (maxPly <= 1 ? 0 : (p.i / maxPly)),
        y: yOf(Math.max(-RANGE, Math.min(RANGE, v))),
      });
    });
    if (!pts.length) return;
    var yz = yOf(0);
    function trace() {
      ctx.beginPath();
      ctx.moveTo(pts[0].x, pts[0].y);
      if (pts.length === 1) { ctx.lineTo(pts[0].x + 0.1, pts[0].y); return; }
      for (var i = 0; i < pts.length - 1; i++) {
        var p0 = pts[i - 1] || pts[i], p1 = pts[i], p2 = pts[i + 1], p3 = pts[i + 2] || p2;
        ctx.bezierCurveTo(p1.x + (p2.x - p0.x) / 6, p1.y + (p2.y - p0.y) / 6,
                          p2.x - (p3.x - p1.x) / 6, p2.y - (p3.y - p1.y) / 6,
                          p2.x, p2.y);
      }
    }

    function rgba(hex, a) {
      return 'rgba(' + parseInt(hex.slice(1, 3), 16) + ',' + parseInt(hex.slice(3, 5), 16) + ',' +
             parseInt(hex.slice(5, 7), 16) + ',' + a + ')';
    }
    var flat = [];
    for (var s = 0; s < pts.length - 1; s++) {
      var p0 = pts[s - 1] || pts[s], p1 = pts[s], p2 = pts[s + 1], p3 = pts[s + 2] || p2;
      var c1x = p1.x + (p2.x - p0.x) / 6, c1y = p1.y + (p2.y - p0.y) / 6;
      var c2x = p2.x - (p3.x - p1.x) / 6, c2y = p2.y - (p3.y - p1.y) / 6;
      for (var t2 = 0; t2 < 28; t2++) {
        var u = t2 / 28, v = 1 - u;

        var w1 = v * v * v, w2 = 3 * v * v * u, w3 = 3 * v * u * u, w4 = u * u * u;
        flat.push({ x: w1 * p1.x + w2 * c1x + w3 * c2x + w4 * p2.x,
                    y: w1 * p1.y + w2 * c1y + w3 * c2y + w4 * p2.y });
      }
    }
    flat.push(pts[pts.length - 1]);

    function scaledY(q, s) { return yz + (q.y - yz) * s; }
    function areaPath() {
      ctx.beginPath();
      ctx.moveTo(flat[0].x, yz);
      for (var f2 = 0; f2 < flat.length; f2++) ctx.lineTo(flat[f2].x, flat[f2].y);
      ctx.lineTo(flat[flat.length - 1].x, yz);
      ctx.closePath();
    }

    areaPath();
    ctx.fillStyle = rgba(color, 0.05);
    ctx.fill();

    var AREA_LAYERS = 24, AREA_STEP = 0.010;
    for (var li = 0; li < AREA_LAYERS; li++) {
      var sIn = li / AREA_LAYERS;
      ctx.beginPath();
      ctx.moveTo(flat[0].x, flat[0].y);
      for (var f4 = 1; f4 < flat.length; f4++) ctx.lineTo(flat[f4].x, flat[f4].y);
      for (var f5 = flat.length - 1; f5 >= 0; f5--) ctx.lineTo(flat[f5].x, scaledY(flat[f5], sIn));
      ctx.closePath();
      ctx.fillStyle = rgba(color, AREA_STEP);
      ctx.fill();
    }
    ctx.strokeStyle = color;
    ctx.lineWidth = 2;
    ctx.lineJoin = 'round'; ctx.lineCap = 'round';
    trace();
    ctx.stroke();
    ctx.fillStyle = color;
    pts.forEach(function (p) {
      ctx.beginPath(); ctx.arc(p.x, p.y, 1.8, 0, Math.PI * 2); ctx.fill();
    });
  }
  plot('b', '#7a5af8');

  plot('w', '#a4d7f5');

  if (w > availW) scroll.scrollLeft = w;
  drawCurveInfo();
}

// Win rate, curve and gradient should animate their updates (user request):
// G.curve is authoritative data; CURVE_VIEW is the interpolated view currently on screen. Each update smooths from the old view to the new values,
// new points 'grow' from the previous point's height; on window resize etc. with no value change, redraw directly without animation.
var CURVE_VIEW = null, CURVE_AN_RAF = 0;
function curveViewCopy(src) {
  return (src || []).filter(function (p) {
    return p && typeof p.b === 'number' && isFinite(p.b);
  }).map(function (p) {
    return { i: p.i || 0, b: p.b, w: (typeof p.w === 'number' && isFinite(p.w)) ? p.w : -(p.b || 0) };
  }).sort(function (a, b) { return a.i - b.i; });
}
function curveViewsEqual(a, b) {
  if (!a || !b || a.length !== b.length) return false;
  for (var i = 0; i < a.length; i++) {
    if (a[i].i !== b[i].i || Math.abs(a[i].b - b[i].b) > 0.01 || Math.abs(a[i].w - b[i].w) > 0.01)
      return false;
  }
  return true;
}
function curveInterpView(from, to, t) {
  var out = [];
  to.forEach(function (p) {
    var src = null;
    for (var i = 0; i < from.length; i++) if (from[i].i === p.i) { src = from[i]; break; }
    if (!src && from.length) {
      src = (p.i > from[from.length - 1].i) ? from[from.length - 1] : from[0];
    }
    if (!src) src = { b: 0, w: 0 };
    out.push({ i: p.i, b: src.b + (p.b - src.b) * t, w: src.w + (p.w - src.w) * t });
  });
  return out;
}
function drawCurveView(view) {
  var real = G.curve;
  G.curve = view;
  try { drawCurveNow(); } finally { G.curve = real; }
}
function drawCurve() {
  var target = curveViewCopy(G.curve);
  if (!CURVE_VIEW) { CURVE_VIEW = target; drawCurveView(target); return; }
  if (curveViewsEqual(CURVE_VIEW, target)) { drawCurveView(CURVE_VIEW); return; }
  if (CURVE_AN_RAF) { cancelAnimationFrame(CURVE_AN_RAF); CURVE_AN_RAF = 0; }
  var from = CURVE_VIEW, t0 = (window.performance && performance.now) ? performance.now() : Date.now();
  function frame(now) {
    var t = Math.min(1, (now - t0) / 340);
    var e = 1 - Math.pow(1 - t, 3);
    CURVE_VIEW = curveInterpView(from, target, e);
    drawCurveView(CURVE_VIEW);
    if (t < 1) CURVE_AN_RAF = requestAnimationFrame(frame);
    else { CURVE_VIEW = target; CURVE_AN_RAF = 0; }
  }
  CURVE_AN_RAF = requestAnimationFrame(frame);
}

var CURVE_GEO = null, CURVE_HOVER = null;

function curveLastPoint() {
  var out = null;
  G.curve.forEach(function (p) {
    if (typeof p.b !== 'number' || !isFinite(p.b)) return;
    if (!out || (p.i || 0) >= (out.i || 0)) out = p;
  });
  return out;
}
function curvePointAt(ply) {
  var out = null, best = Infinity;
  G.curve.forEach(function (p) {
    if (typeof p.b !== 'number' || !isFinite(p.b)) return;
    var d = Math.abs((p.i || 0) - ply);
    if (d < best) { best = d; out = p; }
  });
  return out;
}
function curvePlyX(ply) {
  if (!CURVE_GEO) return 0;
  var g = CURVE_GEO, n = g.maxPly || 0;
  return g.x0 + ((n <= 1) ? 0 : (g.x1 - g.x0) * (ply / n));
}
function curveHoverLine(p) {
  var ln = els.curveHover;
  if (!ln) return;
  if (!p || !CURVE_GEO) { ln.style.display = 'none'; return; }
  ln.style.left = curvePlyX(p.i || 0) + 'px';
  ln.style.height = CURVE_GEO.H + 'px';
  ln.style.display = 'block';
}
// Black/white win-rate number refresh too fast, affecting engine performance, 3x/s is enough (user request):
// the curve animation touched the win-rate number and bar width every frame (~60fps, 340 ms per segment); during evaluation/analysis
// combined with engine ticks that was dozens of DOM writes per second, competing with the 8-thread search for the same UI/message pump.
// Throttle number and bar width to 3x/s; hover must respond instantly, so it uses the force path.
var CI_NUM_MS = 333, ciNumT = 0, ciNumTimer = 0;
// `textContent = same value` still replaces the text node and triggers a DOM change - during evaluation
// three no-change writes per second also occupy the UI thread. Cache last frame's text / bar width and do not touch the DOM if unchanged.
var ciLastTxt = { bs: null, bw: null, ws: null, ww: null };
var ciLastBar = { b: null, w: null };
function ciText(node, key, txt) {
  if (!node || ciLastTxt[key] === txt) return;
  ciLastTxt[key] = txt;
  node.textContent = txt;
}
function ciBar(node, key, ratio) {
  var r = (typeof ratio === 'number' && isFinite(ratio)) ? ratio : 0;
  if (ciLastBar[key] === r) return;
  ciLastBar[key] = r;
  paintCiBar(node, r);
}
function drawCurveInfo(force) {
  var hover = (CURVE_HOVER != null);
  var p = hover ? curvePointAt(CURVE_HOVER) : curveLastPoint();
  var b = p ? p.b : null;
  curveHoverLine(hover ? p : null);
  var now = Date.now();
  if (!force && !hover && now - ciNumT < CI_NUM_MS) {
    if (!ciNumTimer) {
      ciNumTimer = setTimeout(function () {
        ciNumTimer = 0;
        drawCurveInfo(true);       // Chase one final frame: guarantee the final value lands on the number
      }, Math.max(0, CI_NUM_MS - (now - ciNumT)));
    }
    return;
  }
  if (ciNumTimer) { clearTimeout(ciNumTimer); ciNumTimer = 0; }
  ciNumT = now;
  if (b == null) {
    ciText(els.ci_b_score, 'bs', '-');
    ciText(els.ci_b_win, 'bw', '-');
    ciText(els.ci_w_score, 'ws', '-');
    ciText(els.ci_w_win, 'ww', '-');
    ciBar(els.ci_b_win, 'b', 0); ciBar(els.ci_w_win, 'w', 0);
    return;
  }
  var wb = scoreWin(b);
  ciText(els.ci_b_score, 'bs', scoreTxt(b));
  ciText(els.ci_b_win, 'bw', Math.round(wb * 100) + '%');
  ciText(els.ci_w_score, 'ws', scoreTxt(-b));
  ciText(els.ci_w_win, 'ww', Math.round((1 - wb) * 100) + '%');
  ciBar(els.ci_b_win, 'b', wb); ciBar(els.ci_w_win, 'w', 1 - wb);
}
function paintCiBar(node, ratio) {
  if (!node || !node.parentNode || !node.parentNode.parentNode) return;
  var row = node.parentNode.parentNode;      // .v → .cir → .ci
  if (!row || !row.classList || !row.classList.contains('ci')) return;
  var r = (typeof ratio === 'number' && isFinite(ratio)) ? ratio : 0;
  if (r < 0) r = 0; if (r > 1) r = 1;
  row.style.setProperty('--wr', (r * 100).toFixed(2) + '%');
}

function wireCurveHover() {
  var cv = els.curve;
  if (!cv || cv.__gbHover) return;
  cv.__gbHover = true;
  cv.addEventListener('mousemove', function (e) {
    if (!CURVE_GEO || !G.curve.length) return;
    var r = cv.getBoundingClientRect();
    var g = CURVE_GEO, n = g.maxPly || 0;
    if (n <= 0) return;
    var mx = Math.max(g.x0, Math.min(g.x1, e.clientX - r.left));
    var ply = Math.round((mx - g.x0) / (g.x1 - g.x0) * n);
    var p = curvePointAt(ply);
    if (!p) return;
    CURVE_HOVER = p.i || 0;
    drawCurveInfo(true);
  });
  cv.addEventListener('mouseleave', function () {
    CURVE_HOVER = null;
    drawCurveInfo(true);
  });
}

var HIST_KEY = 'gbcalc.history.v1';
var SAVED_KEY = 'gbcalc.saved.v1';
var HIST_MAX = 150;

function loadHist() {
  try { return JSON.parse(localStorage.getItem(HIST_KEY) || '[]'); } catch (e) { return []; }
}
function saveHist(list) {
  try { localStorage.setItem(HIST_KEY, JSON.stringify(list.slice(0, HIST_MAX))); } catch (e) {}
}
function loadSaved() {
  try { return JSON.parse(localStorage.getItem(SAVED_KEY) || '[]'); } catch (e) { return []; }
}
function saveSaved(list) {
  try { localStorage.setItem(SAVED_KEY, JSON.stringify(list)); } catch (e) {}
}
function addRecord(rec) {
  var list = loadHist();
  list.push(rec);
  while (list.length > HIST_MAX) list.shift();
  saveHist(list);
}
function saveCurrent() {
  if (!G.moves.length) return;
  var rec = { ts: Date.now(), src: 'local', rule: S.rule, first: S.side,
              moves: G.moves.map(function (m) { return [m.x, m.y, m.c]; }) };

  if (S.egLocked && S.egBase && S.egBase.length) { rec.eg = true; rec.egLen = S.egBase.length; }
  else if (S.mode === 'endgame') { rec.eg = true; rec.egLen = G.moves.length; }
  addRecord(rec);
}

var DR = { tab: 'hist', sel: {}, kb: -1 };
function openDrawer(tab) {
  DR.tab = tab || DR.tab;
  DR.sel = {};
  DR.kb = -1;
  if (els.dr_all) els.dr_all.textContent = T('selAll');
  els.drawer.hidden = false;
  [].forEach.call(els.drawer.querySelectorAll('.tab'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tab') === DR.tab);
  });

  els.dr_save.classList.toggle('ghost-slot', DR.tab !== 'hist');
  renderDrawer();
}
function closeDrawer() { els.drawer.hidden = true; closeCtx(); }

function listOfTab() { return (DR.tab === 'hist') ? loadHist() : loadSaved(); }
// ---- history drawer: autosave + saved pages, multi-select, import / export ----
function renderDrawer() {
  if (els.t_drTip) els.t_drTip.textContent = T('drTip');
  var list = listOfTab();
  els.drCount.textContent = list.length + (DR.tab === 'hist' ? ' / ' + HIST_MAX : '');
  els.drList.innerHTML = '';

  if (els.dr_all) els.dr_all.textContent = drAllSelected() ? T('selNone') : T('selAll');
  if (!list.length) {
    els.drList.innerHTML = '<div class="empty">—</div>';
    return;
  }
  list.slice().reverse().forEach(function (h, ri) {
    var idx = list.length - 1 - ri;
    var d = document.createElement('div');
    d.className = 'item' + (DR.sel[idx] ? ' sel' : '');
    d.setAttribute('data-idx', String(idx));
    var cb = document.createElement('input');
    cb.type = 'checkbox';
    cb.checked = !!DR.sel[idx];
    cb.onclick = function (e) {
      e.stopPropagation();
      DR.sel[idx] = cb.checked;
      d.classList.toggle('sel', cb.checked);
    };
    var srcTxt = h.src === 'desktop' ? T('srcDesktop')
               : (h.src === 'bookmark' ? T('srcBookmark')
               : (h.src === 'vis' ? T('visSrc') : T('srcLocal')));
    var no = document.createElement('span');
    no.className = 'no'; no.textContent = '#' + (idx + 1);

    var nm = document.createElement('span');
    nm.className = 'nm'; nm.textContent = h.name || '';
    var src = document.createElement('span');
    src.className = 'src'; src.textContent = srcTxt;

    var egTag = null;
    if (h.eg) {
      egTag = document.createElement('span');
      egTag.className = 'tag'; egTag.textContent = 'Endgame';
    }
    var ts = document.createElement('span');

    ts.textContent = (h.ts ? new Date(h.ts).toLocaleString(S.lang === 'en' ? 'en-US' : 'zh-CN') : '');
    var m = document.createElement('span');
    var mn = (h.moves && h.moves.length) || 0;
    m.className = 'm'; m.textContent = T('nMoves').replace('{n}', String(mn));
    d.appendChild(cb); d.appendChild(no); d.appendChild(nm); d.appendChild(src);
    if (egTag) d.appendChild(egTag);
    d.appendChild(ts); d.appendChild(m);

    d.onclick = function () { openFromHistoryIndex(idx); };

    d.oncontextmenu = function (e) {
      e.preventDefault();

      DR.sel = {};
      DR.sel[idx] = true;
      [].forEach.call(els.drList.querySelectorAll('.item'), function (n) {
        var on = (n === d);
        n.classList.toggle('sel', on);
        var c = n.querySelector('input[type=checkbox]');
        if (c) c.checked = on;
      });
      showCtx(e, idx);
    };
    els.drList.appendChild(d);
  });
}
function selectedIdx() {
  return Object.keys(DR.sel).filter(function (k) { return DR.sel[k]; })
    .map(function (k) { return +k; }).sort(function (a, b) { return a - b; });
}

function drKbPaint() {
  [].forEach.call(els.drList.querySelectorAll('.item'), function (n) {
    var idx = +(n.getAttribute('data-idx') || -1);
    var on = idx === DR.kb;
    n.classList.toggle('kb', on);
    if (on && n.scrollIntoView) { try { n.scrollIntoView({ block: 'nearest' }); } catch (e) {} }
  });
}
function drKeyNav(d) {
  var list = listOfTab();
  if (!els.drList || !list.length) return;
  if (DR.kb < 0 || DR.kb >= list.length) DR.kb = list.length - 1;
  DR.kb = Math.max(0, Math.min(list.length - 1, DR.kb + d));
  drKbPaint();
}
function drKbEnter() {
  if (DR.kb >= 0 && DR.kb < listOfTab().length) openFromHistoryIndex(DR.kb);
}
function visKbPaint() {
  if (!els.vdList) return;
  [].forEach.call(els.vdList.querySelectorAll('.vd-item'), function (n) {
    var idx = +(n.getAttribute('data-idx') || -1);
    var on = idx === VIS.kb;
    n.classList.toggle('kb', on);
    if (on && n.scrollIntoView) { try { n.scrollIntoView({ block: 'nearest' }); } catch (e) {} }
  });
}
function visKeyNav(d) {
  if (!els.vdList || !VIS.list.length) return;
  if (VIS.kb < 0 || VIS.kb >= VIS.list.length) VIS.kb = VIS.idx;
  VIS.kb = Math.max(0, Math.min(VIS.list.length - 1, VIS.kb + d));
  visKbPaint();
}
function visKbEnter() {
  if (VIS.kb >= 0 && VIS.kb < VIS.list.length) { VIS.idx = VIS.kb; VIS.kb = -1; visRefreshView(); }
}
document.addEventListener('keydown', function (e) {
  var t = e.target;
  if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA')) return;
  if (G.fwd && G.fwd.on && G.fwd.line.length) return;
  var visOpen = !!(els.visDrawer && !els.visDrawer.hidden);
  var drOpen = !!(els.drawer && !els.drawer.hidden);
  if (visOpen && !drOpen) {
    if (e.key === 'ArrowRight' || e.key === 'ArrowDown') { visKeyNav(1); e.preventDefault(); }
    else if (e.key === 'ArrowLeft' || e.key === 'ArrowUp') { visKeyNav(-1); e.preventDefault(); }
    else if (e.key === 'Enter') { visKbEnter(); e.preventDefault(); }
    return;
  }
  if (drOpen) {
    if (e.key === 'ArrowUp' || e.key === 'ArrowRight') { drKeyNav(1); e.preventDefault(); }
    else if (e.key === 'ArrowDown' || e.key === 'ArrowLeft') { drKeyNav(-1); e.preventDefault(); }
    else if (e.key === 'Enter') { drKbEnter(); e.preventDefault(); }
    return;
  }

  if (G.review && !RV_MODE) {
    if (e.key === 'ArrowLeft') { rvGoTo(G.review.k - 1); e.preventDefault(); }
    else if (e.key === 'ArrowRight') { rvGoTo(G.review.k + 1); e.preventDefault(); }
    else if ((e.key === ' ' || e.code === 'Space') && G.review.kind === 'replay') {
      rvSetPlaying(!G.rvPlaying); e.preventDefault();
    }
    return;
  }

  if (!RV_MODE && !e.ctrlKey && !e.altKey && !e.metaKey) {
    if (e.key === 'ArrowLeft') { stepBack(); e.preventDefault(); }
    else if (e.key === 'ArrowRight') { stepForward(); e.preventDefault(); }
  }
});

function renameRecord(idx, val) {
  var list = listOfTab();
  if (!list[idx]) return false;
  var nm = String(val == null ? '' : val).replace(/[\r\n\t]+/g, ' ').trim().slice(0, 40);
  if (nm) list[idx].name = nm; else delete list[idx].name;
  if (DR.tab === 'hist') saveHist(list); else saveSaved(list);
  renderDrawer();
  toast(T('renamed'));
  return true;
}

function beginRename(idx) {
  var item = els.drList.querySelector('.item[data-idx="' + idx + '"]');
  var span = item ? item.querySelector('.nm') : null;
  if (!span) return false;
  var rec = listOfTab()[idx] || {};
  var inp = document.createElement('input');
  inp.type = 'text'; inp.className = 'rn'; inp.maxLength = 40;
  inp.value = rec.name || '';
  inp.placeholder = T('namePh');
  var settled = false;
  function settle(keep) {
    if (settled) return;
    settled = true;
    if (keep) renameRecord(idx, inp.value); else renderDrawer();
  }
  inp.onkeydown = function (e) {
    e.stopPropagation();
    if (e.key === 'Enter') { e.preventDefault(); settle(true); }
    else if (e.key === 'Escape') { e.preventDefault(); settle(false); }
  };
  inp.onblur = function () { settle(true); };
  inp.onclick = function (e) { e.stopPropagation(); };
  span.textContent = '';
  span.appendChild(inp);
  inp.focus();
  try { inp.select(); } catch (e) {}
  return true;
}

var CTX = { idx: -1 };
function closeCtx() { if (els.ctxMenu) els.ctxMenu.hidden = true; CTX.idx = -1; }

function showCtx(ev, idx) {
  var m = els.ctxMenu;
  if (!m) return;
  CTX.idx = idx;
  m.innerHTML = '';
  var items = [
    [T('ctxOpen'), false, function () { openFromHistoryIndex(idx); }],
    [T('ctxRename'), false, function () { beginRename(idx); }],
    [T('ctxExport'), false, function () { exportRecords([listOfTab()[idx]], exportNameOf(idx)); }],
  ];
  if (DR.tab === 'hist') items.push([T('ctxToSaved'), false, function () { moveToSaved([idx]); }]);
  items.push([T('ctxDel'), true, function () { deleteIndexes([idx]); }]);
  items.forEach(function (it) {
    var b = document.createElement('button');
    b.type = 'button';
    b.textContent = it[0];
    if (it[1]) b.className = 'danger';
    b.onclick = function (e) { e.stopPropagation(); closeCtx(); it[2](); };
    m.appendChild(b);
  });
  m.hidden = false;
  var w = m.offsetWidth, h = m.offsetHeight;
  m.style.left = Math.max(6, Math.min(ev.clientX, window.innerWidth - w - 6)) + 'px';
  m.style.top = Math.max(6, Math.min(ev.clientY, window.innerHeight - h - 6)) + 'px';
  return true;
}
function exportNameOf(idx) {
  var h = listOfTab()[idx] || {};
  return (h.name ? h.name : 'gomoku-game-' + (idx + 1)) + '.txt';
}

function deleteIndexes(idxs) {
  idxs = (idxs || []).slice().sort(function (a, b) { return a - b; });
  if (!idxs.length) return 0;
  var list = listOfTab().filter(function (_, i) { return idxs.indexOf(i) < 0; });
  if (DR.tab === 'hist') saveHist(list); else saveSaved(list);
  DR.sel = {};
  renderDrawer();
  return idxs.length;
}

function moveToSaved(idxs) {
  var hist = loadHist(), picked = [];
  (idxs || []).forEach(function (i) { if (hist[i]) picked.push(hist[i]); });
  if (!picked.length) return 0;
  saveSaved(loadSaved().concat(picked));
  saveHist(hist.filter(function (_, i) { return idxs.indexOf(i) < 0; }));
  DR.sel = {};
  openDrawer('saved');
  return picked.length;
}

function openFromHistoryIndex(idx) {
  var h = listOfTab()[idx];
  if (!h) return false;
  closeCtx();
  if (RV_MODE) { reviewLoad(recordForReview(h, true)); closeDrawer(); return true; }
  openReviewWindow(h, true);
  closeDrawer();
  return true;
}

var HIST_TXT_HEAD = {
  zh: '# Meter Gomoku · 历史导出 v1\n' +
      '# 每行一局：<名字>\\t<局面代码>（名字可空；代码 = 小写列字母 + 行号，逐手拼接，与 gomocalc.com 同格式）\n' +
      '# 「#」开头的行是注释，导入时跳过。\n',
  en: '# Gomoku Trainer · history export v1\n' +
      '# One game per line: <name>\\t<position code> (name optional; code = lowercase column letter + row, moves concatenated, same format as gomocalc.com)\n' +
      '# Lines starting with "#" are comments and are skipped on import.\n',
};
function histTxtOf(list) {
  var head = HIST_TXT_HEAD[S.lang] || HIST_TXT_HEAD.zh;
  return head + (list || []).map(function (h) {
    var nm = String((h && h.name) || '').replace(/[\r\n\t]+/g, ' ');
    return nm + '\t' + movesToCode(h && h.moves);
  }).join('\n') + '\n';
}

function exportRecords(list, fname) {
  list = (list || []).filter(Boolean);
  if (!list.length) { toast(T('expNone')); return 0; }
  var txt = histTxtOf(list);
  var name = fname || ('gomoku-history-' + list.length + '.txt');
  if (HOST) {
    tellHost({ type: 'saveTxt', name: name, data: txt, n: list.length });
    return list.length;
  }
  try {
    var a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([txt], { type: 'text/plain;charset=utf-8' }));
    a.download = name;
    document.body.appendChild(a); a.click();
    setTimeout(function () { a.remove(); }, 4000);
  } catch (e) { return 0; }
  toast(T('expDone').replace('{n}', String(list.length)));
  return list.length;
}

function exportSelected() {
  var list = listOfTab(), idx = selectedIdx();
  var picked = idx.length ? idx.map(function (i) { return list[i]; }) : list;
  var nm = (picked.length === 1 && picked[0] && picked[0].name) ? picked[0].name : '';
  return exportRecords(picked, nm ? nm + '.txt' : '');
}

function parseHistTxt(text) {
  var out = [];
  var lines = String(text == null ? '' : text).replace(/^\uFEFF/, '').split(/\r?\n/);
  for (var i = 0; i < lines.length; i++) {
    var line = lines[i].replace(/\s+$/, '');
    if (!line || /^\s*#/.test(line)) continue;
    var name = '', code = line;
    var tab = line.indexOf('\t');
    if (tab >= 0) { name = line.slice(0, tab).trim(); code = line.slice(tab + 1); }
    var mv = parseCode(code);
    if (!mv.length) continue;
    var rec = { ts: Date.now() + i, src: 'local', rule: S.rule,
                moves: mv.map(function (m) { return [m[0], m[1], m[2]]; }) };
    name = name.replace(/[\r\n\t]+/g, ' ').trim().slice(0, 40);
    if (name) rec.name = name;
    out.push(rec);
  }
  return out;
}

function importHist(text) {
  if (text == null) { toast(T('impFail')); return 0; }
  var recs = parseHistTxt(text);
  if (!recs.length) { toast(T('impNone')); return 0; }
  var list = loadHist().concat(recs);
  while (list.length > HIST_MAX) list.shift();
  saveHist(list);
  if (DR.tab === 'hist') renderDrawer();
  toast(T('impDone').replace('{n}', String(recs.length)));

  tellHost({ type: 'histImported', n: recs.length,
             fp: recs.map(function (r) {
               return (r.name || '') + '=' + movesToCode(r.moves);
             }).join(' | ') });
  return recs.length;
}

function testHistExport() {
  var seed = [
    { ts: 1700000000000, src: 'local', name: '导出样本A', rule: 0,
      moves: [[7, 7, 1], [8, 7, 2], [7, 8, 1], [8, 8, 2], [7, 9, 1],
              [8, 9, 2], [7, 10, 1], [8, 10, 2], [7, 11, 1]] },
    { ts: 1700000001000, src: 'local', rule: 0, moves: [[0, 0, 1], [1, 0, 2], [0, 1, 1]] },
  ];
  saveHist(seed);
  renderDrawer();
  return exportRecords(seed, 'gb-hist-roundtrip.txt');
}

function pickImport() {
  if (HOST) { tellHost({ type: 'openTxt' }); return true; }
  if (els.file_imp) { els.file_imp.value = ''; els.file_imp.click(); return true; }
  return false;
}

function toast(msg) {
  if (!msg) return;
  if (RV_MODE) { if (els.t_drTip) els.t_drTip.textContent = msg; return; }
  setStat(null, msg);
}

var APP_VERSION = '4.52';

var UPDATE_URL = 'https://wwbbj.lanzout.com/b016l49aqj';
var UPDATE_PWD = '15';

function checkUpdate() {
  if (HOST) { tellHost({ type: 'checkUpdate' }); return; }
  openUpdatePage();
}

function openBrowserShell() {
  if (HOST) { tellHost({ type: 'openShell' }); return; }
  window.open(UPDATE_URL, '_blank');
}

function openUpdatePage() {
  try { if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(UPDATE_PWD); }
  catch (e) {  }
  if (HOST) { tellHost({ type: 'copy', text: UPDATE_PWD }); tellHost({ type: 'openUrl', url: UPDATE_URL }); return; }
  window.open(UPDATE_URL, '_blank');
  toast(T('updateOpened').replace('{p}', UPDATE_PWD));
}

/* the About dialog links back to the project home page (GitHub Pages) */
var HOME_URL = 'https://xiaoxu4452.github.io/Meter-Gomoku/';
function openHome() {
  if (HOST) { tellHost({ type: 'openUrl', url: HOME_URL }); return; }
  window.open(HOME_URL, '_blank');
}
try { window.gbOpenHome = openHome; } catch (e) {}

function escHtml(s) {
  return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}
function abEsc(t) { return escHtml(String(t == null ? '' : t).replace(/\*\*/g, '')); }
var AB_BUILT = false;
function renderAbout() {
  if (!els.about || !els.ab_body) return;
  var h = '';
  h += '<div class="ab-app">' + escHtml(T('aboutApp')) + '</div>';
  h += '<div class="ab-ver">' + escHtml(T('aboutVer')) + ' <b>v' + escHtml(APP_VERSION) + '</b></div>';
  h += '<div id="abSys">' + renderAboutSys() + '</div>';

  h += '<div class="ab-h2">' + escHtml(T('aboutGuide')) + '</div>';
  (T('aboutGuideList') || []).forEach(function (sec) {
    h += '<div class="ab-g-sec"><div class="ab-g-t">' + escHtml(sec.t) + '</div>';
    (sec.ps || []).forEach(function (p) { h += '<p class="ab-g-p">' + abEsc(p) + '</p>'; });
    h += '</div>';
  });

  h += '<div class="ab-h2">' + escHtml(T('aboutFeat')) + '</div><ul class="ab-ul">';
  (T('aboutFeatList') || []).forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
  h += '</ul>';

  h += '<div class="ab-h2">' + escHtml(T('aboutKeys')) + '</div>';
  h += '<table class="ab-tb ab-keys"><tbody>';
  (T('aboutKeysList') || []).forEach(function (r) {
    h += '<tr><td class="ab-k">' + abEsc(r[0]) + '</td><td class="ab-d">' + abEsc(r[1]) + '</td></tr>';
  });
  h += '</tbody></table>';

  h += '<div class="ab-h2">' + escHtml(T('aboutOss')) + '</div>';
  h += '<table class="ab-tb"><tbody>';
  (T('aboutOssList') || []).forEach(function (r) {
    h += '<tr><td class="ab-n">' + abEsc(r[0]) + '</td><td class="ab-d">' + abEsc(r[1]) +
         '</td><td class="ab-l">' + abEsc(r[2]) + '</td></tr>';
  });
  h += '</tbody></table>';
  h += '<div class="ab-lic">' + escHtml(T('aboutOssNote')) + '</div>';

  h += '<div class="ab-h2">' + escHtml(T('aboutLic')) + '</div>';
  h += '<div class="ab-lic">' + abEsc(T('aboutLicText')) + '</div>';

  h += '<div class="ab-h2">' + escHtml(T('aboutUpdates')) + '</div>';
  (T('aboutUpdateList') || []).forEach(function (sec) {
    var items = (sec && sec.items) || [];
    if (!items.length) return;
    if (sec.v) h += '<div class="ab-vtag">v' + escHtml(sec.v) + '</div>';
    h += '<ul class="ab-ul ab-news">';
    items.forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
    h += '</ul>';
  });
  var keep = AB_BUILT ? els.ab_body.scrollTop : 0;
  els.ab_body.innerHTML = h;
  /* The Home key in the title row changes text with the language; one click returns to the project home page */
  if (els.ab_home) {
    els.ab_home.textContent = (S.lang === 'en' ? 'Homepage' : '主页');
    els.ab_home.onclick = openHome;
  }
  AB_BUILT = true;
  if (keep) els.ab_body.scrollTop = keep;
}

function refreshAboutSys() {
  if (!AB_BUILT || !els.about || els.about.hidden || !els.ab_body) return;
  var host = els.ab_body.querySelector('#abSys');
  if (!host) { renderAbout(); return; }
  var html = renderAboutSys();
  if (host.__last === html) return;
  host.__last = html;
  var st = els.ab_body.scrollTop;
  host.innerHTML = html;
  els.ab_body.scrollTop = st;
}

function openAbout() {
  renderAbout();
  if (els.about) { els.about.hidden = false; els.ab_body.scrollTop = 0; }
}
function closeAbout() { if (els.about) els.about.hidden = true; }
function wireAbout() {
  if (els.btn_about) els.btn_about.onclick = openAbout;
  if (els.ab_close) els.ab_close.onclick = closeAbout;
  if (els.about) els.about.addEventListener('click', function (e) {
    if (e.target === els.about) closeAbout();
  });
}

function drAllSelected() {
  var list = listOfTab();
  if (!list.length) return false;
  for (var i = 0; i < list.length; i++) if (!DR.sel[i]) return false;
  return true;
}
function wireDrawer() {
  [].forEach.call(els.drawer.querySelectorAll('.tab'), function (b) {
    b.onclick = function () { openDrawer(b.getAttribute('data-tab')); };
  });

  if (els.dr_all) els.dr_all.onclick = function () {
    var list = listOfTab();
    if (!list.length) return;
    if (drAllSelected()) { DR.sel = {}; }
    else { DR.sel = {}; for (var j = 0; j < list.length; j++) DR.sel[j] = true; }
    els.dr_all.textContent = drAllSelected() ? T('selNone') : T('selAll');
    renderDrawer();
  };
  els.dr_close.onclick = closeDrawer;

  document.addEventListener('mousedown', function (e) {
    if (e.button !== 0 || els.drawer.hidden) return;
    if (els.drawer.contains(e.target)) return;
    if (e.target && e.target.closest && e.target.closest('#btn_history')) return;
    if (e.target && e.target.closest && e.target.closest('#ctxMenu')) return;
    closeDrawer();
  });
  els.dr_exp.onclick = exportSelected;
  els.dr_imp.onclick = pickImport;
  els.dr_save.onclick = function () { moveToSaved(selectedIdx()); };
  els.dr_del.onclick = function () { deleteIndexes(selectedIdx()); };
  els.dr_open.onclick = function () {
    var idx = selectedIdx();
    if (!idx.length) return;
    openFromHistoryIndex(idx[0]);
  };
  if (els.file_imp) {
    els.file_imp.onchange = function () {
      var f = els.file_imp.files && els.file_imp.files[0];
      if (!f) return;
      var fr = new FileReader();
      fr.onload = function () { importHist(String(fr.result || '')); };
      fr.onerror = function () { toast(T('impFail')); };
      fr.readAsText(f, 'utf-8');
    };
  }

  document.addEventListener('click', function (e) {
    if (els.ctxMenu && !els.ctxMenu.hidden && !els.ctxMenu.contains(e.target)) closeCtx();
  }, true);
  document.addEventListener('contextmenu', function (e) {

    var t = e.target;
    var onItem = !!(t && t.closest && t.closest('.item, #ctxMenu'));
    if (els.ctxMenu && !els.ctxMenu.hidden && !onItem) closeCtx();
  }, true);

  els.drList.addEventListener('contextmenu', function (e) {
    var it = e.target && e.target.closest ? e.target.closest('.item') : null;
    if (!it) return;
    var idx = +it.getAttribute('data-idx');
    if (isNaN(idx)) return;
    e.preventDefault();
    e.stopPropagation();
    DR.sel = {};
    DR.sel[idx] = true;
    [].forEach.call(els.drList.querySelectorAll('.item'), function (n) {
      var on = (n === it);
      n.classList.toggle('sel', on);
      var c = n.querySelector('input[type=checkbox]');
      if (c) c.checked = on;
    });
    showCtx(e, idx);
  });
  window.addEventListener('keydown', function (e) { if (e.key === 'Escape') closeCtx(); });
  els.drList.addEventListener('scroll', closeCtx);
}

function recordForReview(h, hist) {

  var fromHist = (hist === undefined) ? !!(h && h.hist) : !!hist;
  return {
    ts: (h && h.ts) || Date.now(),
    src: (h && h.src) || 'local',
    hist: fromHist,

    eg: !!(h && h.eg), egLen: (h && h.egLen) || 0, vc: !!(h && h.vc),
    moves: ((h && h.moves) || []).map(function (a) { return [a[0], a[1], a[2] || 0]; })
      .filter(function (a) { return a[0] != null && a[1] != null; }),
  };
}

function openReviewWindow(rec, hist) {
  var payload = rec ? recordForReview(rec, hist)
                    : { ts: Date.now(), src: 'local', hist: !!hist, moves: [] };
  if (HOST) {
    tellHost({ type: 'openReview', record: payload });
    return true;
  }

  try { localStorage.setItem('gbcalc.review.pending', JSON.stringify(payload)); } catch (e) {}
  var w = window.open('calc.html?rv=1', 'gb_review');
  return !!w;
}

function openReviewFromBoard() {
  openReviewWindow(G.moves.length ? {
    ts: Date.now(), src: 'local',
    moves: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
  } : null, false);
}

function openRecord(h) {
  var mv = (h.moves || []).map(function (a) {
    return { x: a[0], y: a[1], c: a[2] || 0 };
  }).filter(function (m) { return m.x != null && m.y != null; });
  G.loaded = { moves: mv, src: h.src || 'local' };
  G.board = newBoard();
  G.moves = [];
  mv.forEach(function (m) {
    var c = m.c || ((G.moves.length % 2 === 0) ? 1 : 2);
    m.c = c;
    G.board[m.y][m.x] = c; G.moves.push({ x: m.x, y: m.y, c: c });
  });
  G.curve = []; G.heat = []; G.nums = []; G.missRings = []; G.redo = []; G.review = null;
  recomputeOver();

  if (h.vc && !RV_MODE && S.mode !== 'endgame') {

    S.egLocked = false; S.egBase = null;
    S.mode = 'endgame';
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
      x.classList.toggle('on', x.getAttribute('data-mode') === 'endgame');
    });
    save();
  }

  if (h.eg && !RV_MODE) {
    var baseN = Math.max(0, Math.min(h.egLen || mv.length, mv.length));
    S.egBase = mv.slice(0, baseN).map(function (m) { return [m.x, m.y, m.c]; });
    S.egLocked = S.egBase.length > 0;
    if (S.mode !== 'place') {
      S.mode = 'place';
      [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
        x.classList.toggle('on', x.getAttribute('data-mode') === 'place');
      });
    }
    save();
  }
  hideReviewNav();
  setMissBox();
  closeDrawer();
  paint();
  refreshUI();
  refreshCoach();
}

var VIS_LIST_MAX = 150;

var VIS = { list: [], idx: 0, busy: false, result: null, seq: 0, queued: false, tmr: 0,
            sel: null, anchor: -1, edit: false, pick: null, delPts: [], swapSel: null,
            ghosts: [], saveTmr: 0, addOpen: false, undoStack: [], kb: -1,
            vc: false, gateBad: false,
            wd: 0, retry: 0 };

function visSelSet() { if (!VIS.sel) VIS.sel = new Set(); return VIS.sel; }

function visMsg(t) {
  if (els.visMsg) els.visMsg.textContent = t || '';
  visLayout();
}

function visSynthMoves(bl, wh) {
  var bs = [], ws = [];
  (bl || []).forEach(function (p) { bs.push({ x: p.x, y: p.y, c: 1 }); });
  (wh || []).forEach(function (p) { ws.push({ x: p.x, y: p.y, c: 2 }); });
  var mv = [], bi = 0, wi = 0;
  for (var i = 0; i < bs.length + ws.length; i++) {
    var takeB = (i % 2 === 0);
    var p = takeB ? bs[bi++] : ws[wi++];
    if (!p) p = takeB ? ws[wi++] : bs[bi++];
    if (!p) break;
    mv.push([p.x, p.y, p.c]);
  }
  return mv;
}

function visShowMoves(mv) {
  var b = newBoard();
  (mv || []).forEach(function (m) { b[m[1]][m[0]] = m[2]; });
  G.board = b;
  G.moves = (mv || []).map(function (a) { return { x: a[0], y: a[1], c: a[2] }; });
  G.over = false; G.loaded = null; G.review = null;
  G.heat = []; G.coach = []; G.curve = []; G.missRings = []; G.redo = [];
  VIS.ghosts = []; VIS.swapSel = null; VIS.delPts = [];
  paint();
  visUpdateCode();
}

function visUpdateCode() {
  if (!els.visCodeBar || !els.visCode) return;
  var has = !!(G.moves && G.moves.length);
  els.visCodeBar.hidden = !has || visRc.on;
  if (has) els.visCode.value = movesToCode(G.moves);
  visLayout();
}

function visShowResult(r) {
  visShowMoves(visSynthMoves((r && r.black) || [], (r && r.white) || []));
}

function visRefreshView() {
  var has = VIS.list.length > 0;
  VIS.retry = 0;
  var it = VIS.list[VIS.idx];
  var isImg = !!it && it.t === 'img';
  els.visImg.hidden = !isImg;
  els.visInput.hidden = isImg;
  els.btn_vis_del.hidden = !has;
  els.btn_vis_prev.disabled = !has || VIS.idx <= 0;
  els.btn_vis_next.disabled = !has || VIS.idx >= VIS.list.length - 1;
  if (isImg) {
    els.visImg.src = it.d;

    if (!it.w) {
      var probe = new Image();
      probe.onload = function () { it.w = probe.naturalWidth; it.h = probe.naturalHeight; };
      probe.src = it.d;
    }
  } else {
    els.visImg.removeAttribute('src');
    els.visInput.value = it ? it.code : '';
    els.visInput.placeholder = has ? T('visBoxHintCode') : T('visBoxHint');
    if (has && document.activeElement !== els.visInput) els.visInput.focus();
  }
  els.visPos.textContent = has ? (VIS.idx + 1) + ' / ' + VIS.list.length : '0 / 0';
  els.visPos.title = T('visPillTip');
  if (els.vdCount) els.vdCount.textContent = String(VIS.list.length);
  if (els.t_vdTip) els.t_vdTip.textContent = T('visVdTip');
  visRenderDrawer();
  visUpdateCode();
  visAutoRecognize();
}

function visAutoRecognize() {
  var it = VIS.list[VIS.idx];
  if (!it) return;
  if (it.t === 'code') { visShowMoves(it.moves); return; }
  if (VIS.tmr) clearTimeout(VIS.tmr);
  VIS.tmr = setTimeout(function () {
    VIS.tmr = 0;
    if (VIS.busy) { VIS.queued = true; return; }
    visRecognize();
  }, 200);
}

var VIS_RC_DEF = { gray_offset: 50, black_offset: 96, white_offset: 96,
                   black_percent: 33, white_percent: 33 };
var VIS_RC_FIELDS = [
  { k: 'gray_offset',  lo: 0, hi: 255, zh: '灰度偏差', en: 'Gray offset',
    dh: '识别时灰度容差，越大越容易判成棋子',              de: 'Gray tolerance; larger catches more stones' },
  { k: 'black_offset', lo: 0, hi: 255, zh: '黑色偏差', en: 'Black offset',
    dh: '黑子判定的颜色容差，偏大偏小都可能误判',           de: 'Colour tolerance for black stones' },
  { k: 'black_percent', lo: 0, hi: 100, zh: '黑色占比', en: 'Black ratio',
    dh: '黑子判定阈值（0-100），偏严可去噪、偏松可救暗子',   de: 'Black-stone threshold (0-100)' },
  { k: 'white_offset', lo: 0, hi: 255, zh: '白色偏差', en: 'White offset',
    dh: '白子判定的颜色容差，偏大偏小都可能误判',           de: 'Colour tolerance for white stones' },
  { k: 'white_percent', lo: 0, hi: 100, zh: '白色占比', en: 'White ratio',
    dh: '白子判定阈值（0-100），偏严可去噪、偏松可救暗子',   de: 'White-stone threshold (0-100)' }];
var visRc = { on: false, val: {}, base: {}, tmr: 0 };

function visRcLabel(f) { return (S.lang === 'en') ? f.en : f.zh; }
function visRcDesc(f) { return (S.lang === 'en') ? f.de : f.dh; }
function visRcMax(k) {
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) if (VIS_RC_FIELDS[i].k === k) return VIS_RC_FIELDS[i].hi;
  return 255;
}

function visRcNum(k) {
  var v = parseInt(visRc.val[k], 10);
  if (isNaN(v)) v = VIS_RC_DEF[k];
  return v;
}

function visRcBuild() {
  if (!els.visRcBox || els.visRcBox.childElementCount) return;
  for (var k in VIS_RC_DEF) if (visRc.val[k] === undefined) visRc.val[k] = VIS_RC_DEF[k];
  var html = '';
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var f = VIS_RC_FIELDS[i];
    html += '<div class="vis-rcitem" data-k="' + f.k + '">' +
      '<div class="vis-rcnameline">' +
        '<span class="vis-rclab" title="' + visRcDesc(f) + '">' + visRcLabel(f) + '</span>' +
        '<input class="vis-rcinp" type="text" inputmode="numeric" maxlength="3" value="' +
          visRcNum(f.k) + '">' +
      '</div>' +
      '<input class="vis-rcsld" type="range" min="' + f.lo + '" max="' + f.hi + '" step="1" value="' +
        visRcNum(f.k) + '">' +
    '</div>';
  }
  html += '<div class="vis-rcbtns">' +
            '<button class="btn vis-rcbtn-gen"></button>' +
            '<button class="btn vis-rcbtn-cancel"></button>' +
            '<button class="btn vis-rcbtn-ok"></button>' +
          '</div>';
  els.visRcBox.innerHTML = html;
  var gen = els.visRcBox.querySelector('.vis-rcbtn-gen');
  if (gen) { gen.textContent = T('visRcGeneral'); gen.onclick = visRcGeneral; }
  var cnl = els.visRcBox.querySelector('.vis-rcbtn-cancel');
  if (cnl) { cnl.textContent = T('visRcCancel'); cnl.onclick = visRcCancel; }
  var okb = els.visRcBox.querySelector('.vis-rcbtn-ok');
  if (okb) { okb.textContent = T('visRcOk'); okb.onclick = visRcOk; }
  var items = els.visRcBox.querySelectorAll('.vis-rcitem');
  for (var j = 0; j < items.length; j++) {
    (function (item) {
      var k = item.getAttribute('data-k');
      var sld = item.querySelector('.vis-rcsld'), inp = item.querySelector('.vis-rcinp');
      sld.addEventListener('input', function () {
        var v = parseInt(sld.value, 10);
        if (isNaN(v)) return;
        visRc.val[k] = v;
        if (inp) inp.value = String(v);
        visRcLive();
      });
      inp.addEventListener('input', function () {
        var raw = String(inp.value).replace(/[^0-9]/g, '');
        var v = parseInt(raw, 10);
        if (raw !== '' && !isNaN(v) && v >= 0 && v <= visRcMax(k)) {
          visRc.val[k] = v;
          if (sld) sld.value = String(v);
          visRcLive();
        }
        inp.value = raw;
      });
      inp.addEventListener('blur', function () {
        var v = visRcNum(k);
        visRc.val[k] = v;
        inp.value = String(v);
        if (sld) sld.value = String(v);
        visRcLive();
      });
    })(items[j]);
  }
}

function visRcFill(o) {
  if (!o) return;
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    var v = parseInt(o[k], 10);
    if (!isNaN(v)) visRc.val[k] = v;
  }
  visRcPaint();
}

function visRcPaint() {
  if (!els.visRcBox) return;
  var items = els.visRcBox.querySelectorAll('.vis-rcitem');
  for (var j = 0; j < items.length; j++) {
    var k = items[j].getAttribute('data-k');
    var v = visRcNum(k);
    var sld = items[j].querySelector('.vis-rcsld'), inp = items[j].querySelector('.vis-rcinp');
    if (sld) sld.value = String(v);
    if (inp && document.activeElement !== inp) inp.value = String(v);
  }
}

function visRcSnapshot() {
  var o = {};
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) { var k = VIS_RC_FIELDS[i].k; o[k] = visRcNum(k); }
  return o;
}

function visRcLive() {
  if (visRc.tmr) clearTimeout(visRc.tmr);
  visRc.tmr = setTimeout(function () {
    visRc.tmr = 0;
    visRcPersist();
    if (visRc.on) visAutoRecognize();
  }, 180);
}

function visRcPersist() {
  if (!HOST) return;
  tellHost({ type: 'visRecogPreview', recog: visRcSnapshot() });
}

function visRcGeneral() {
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    visRc.val[k] = VIS_RC_DEF[k];
  }
  visRcPaint();
  visRcLive();
  visMsg(T('visRcGeneralMsg'));
}

function visRcOk() {
  visRcPersist();
  visRcClose(false);
  visMsg(T('visRcOkMsg'));
}

function visRcCancel() {
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    visRc.val[k] = (visRc.base[k] === undefined) ? VIS_RC_DEF[k] : visRc.base[k];
  }
  visRcPaint();
  visRcClose(true);
  visMsg(T('visRcCancelMsg'));
}

function visRcClose(revert) {
  visRc.on = false;
  if (visRc.tmr) { clearTimeout(visRc.tmr); visRc.tmr = 0; }
  visRcPersist();
  if (els.visRcBox) els.visRcBox.hidden = true;
  visUpdateCode();
  visLayout();
  if (revert) visAutoRecognize();
}

function visRcToggle() {
  if (!els.visRcBox) return;
  if (visRc.on) { visRcClose(false); visMsg(T('visRcOff')); return; }
  visRc.on = true;
  visRcBuild();
  for (var i = 0; i < VIS_RC_FIELDS.length; i++) {
    var k = VIS_RC_FIELDS[i].k;
    visRc.base[k] = visRcNum(k);
  }
  els.visRcBox.hidden = false;
  visRcPaint();
  visUpdateCode();
  visLayout();
  visMsg(T('visRcOn'));
}

function visLayout() {
  if (!els.visBox || !els.visView) return;
  var gapPx = 8;                                  // .vis-view gap:.5rem ≈ 8px
  var used = 0, n = 0, kids = els.visView.children;
  for (var i = 0; i < kids.length; i++) {
    var c = kids[i];
    if (c === els.visBox) continue;
    if (c.hidden || c.offsetParent === null || !c.offsetHeight) continue;
    used += c.offsetHeight; n++;
  }
  var avail = els.visView.clientHeight || 0;
  var h;
  if (avail) h = avail - used - gapPx * (n + 1);
  else h = Math.round(((els.board ? els.board.clientHeight : 480) || 480) * 0.56);
  if (visRc.on) { if (h < 88) h = 88; }
  else { if (h < 170) h = 170; }
  if (h > 460) h = 460;
  els.visBox.style.height = h + 'px';
}

function visMakeRoom() {
  var dropped = false;
  while (VIS.list.length >= VIS_LIST_MAX) {
    VIS.list.shift();
    if (VIS.idx > 0) VIS.idx--;
    VIS.anchor = -1;
    if (VIS.sel) VIS.sel.clear();
    dropped = true;
  }
  return dropped;
}

var VIS_DB = null;
function visDb() {
  if (VIS_DB) return VIS_DB;
  VIS_DB = new Promise(function (res) {
    try {
      var rq = indexedDB.open('gbcalc-vis', 1);
      rq.onupgradeneeded = function () { rq.result.createObjectStore('kv'); };
      rq.onsuccess = function () { res(rq.result); };
      rq.onerror = function () { res(null); };
    } catch (e) { res(null); }
  });
  return VIS_DB;
}
function visPersist() {
  if (VIS.saveTmr) clearTimeout(VIS.saveTmr);
  VIS.saveTmr = setTimeout(function () {
    VIS.saveTmr = 0;
    visDb().then(function (db) {
      if (!db) return;
      try { db.transaction('kv', 'readwrite').objectStore('kv').put(VIS.list.slice(), 'items'); }
      catch (e) {}
    });
  }, 400);
}
function visRestore(cb) {
  visDb().then(function (db) {
    if (!db) { cb(); return; }
    try {
      var rq = db.transaction('kv').objectStore('kv').get('items');
      rq.onsuccess = function () {
        var items = rq.result;
        if (Array.isArray(items)) {
          VIS.list = items.filter(function (it) {
            return it && (it.t === 'img' || it.t === 'code');
          }).slice(-VIS_LIST_MAX);
        }
        cb();
      };
      rq.onerror = function () { cb(); };
    } catch (e) { cb(); }
  });
}

// ---- recognition panel (?vis=1): image drawer, crop, read, manual edit ----
function visAddImage(dataUrl, select) {
  if (!dataUrl || String(dataUrl).indexOf('data:image') !== 0) return false;
  visMakeRoom();
  VIS.list.push({ t: 'img', d: String(dataUrl) });
  if (select) VIS.idx = VIS.list.length - 1;
  visPersist();
  visRefreshView();
  return true;
}

function visAddCode(txt, select) {
  var code = String(txt || '').trim();
  var mv = parseCode(code);
  if (!mv.length) { visMsg(T('visCodeBad')); return false; }
  visMakeRoom();

  var cur = VIS.list[VIS.idx];
  if (cur && cur.t === 'code' && select === 'replace') {
    cur.code = code; cur.moves = mv;
  } else {
    VIS.list.push({ t: 'code', code: code, moves: mv });
    VIS.idx = VIS.list.length - 1;
  }
  visRefreshView();
  visShowMoves(mv);
  visMsg('');
  return true;
}

var CROP = { open: false, img: null, sel: null, drag: null, scale: 1, cssW: 1, cssH: 1, dpr: 1 };

function cropOpen() {
  var it = VIS.list[VIS.idx];
  if (!it || it.t !== 'img') { visMsg(T('visCropNone')); return; }
  var im = new Image();
  im.onload = function () {
    if (!im.naturalWidth || !im.naturalHeight) { visMsg(T('visCropFail')); return; }
    CROP.img = im; CROP.sel = null; CROP.drag = null;

    var maxW = Math.max(240, window.innerWidth * 0.9);
    var maxH = Math.max(200, window.innerHeight * 0.84);
    CROP.scale = Math.min(maxW / im.naturalWidth, maxH / im.naturalHeight, 1);
    CROP.dpr = Math.max(1, window.devicePixelRatio || 1);
    CROP.cssW = Math.max(1, Math.round(im.naturalWidth * CROP.scale));
    CROP.cssH = Math.max(1, Math.round(im.naturalHeight * CROP.scale));
    var cv = els.cropCanvas;
    cv.width = Math.max(1, Math.round(CROP.cssW * CROP.dpr));
    cv.height = Math.max(1, Math.round(CROP.cssH * CROP.dpr));
    cv.style.width = CROP.cssW + 'px';
    cv.style.height = CROP.cssH + 'px';
    CROP.open = true;
    els.visCrop.hidden = false;
    cropDraw(); cropSizeText();
  };
  im.onerror = function () { visMsg(T('visCropFail')); };
  im.src = it.d;
}

function cropDraw() {
  var cv = els.cropCanvas, ctx = cv.getContext('2d');
  var W = CROP.cssW, H = CROP.cssH;
  ctx.setTransform(CROP.dpr, 0, 0, CROP.dpr, 0, 0);
  ctx.clearRect(0, 0, W, H);
  if (CROP.img) ctx.drawImage(CROP.img, 0, 0, W, H);
  var s = CROP.sel;
  if (!s || s.w < 1 || s.h < 1) return;
  ctx.save();
  ctx.fillStyle = 'rgba(0,0,0,.45)';
  ctx.beginPath();
  ctx.rect(0, 0, W, H);
  ctx.rect(s.x, s.y, s.w, s.h);
  ctx.fill('evenodd');
  ctx.strokeStyle = 'rgba(90,190,255,.98)';
  ctx.lineWidth = 1.5;
  ctx.strokeRect(s.x + .5, s.y + .5, s.w - 1, s.h - 1);
  ctx.strokeStyle = 'rgba(90,190,255,.42)';
  ctx.lineWidth = 1;
  ctx.beginPath();
  for (var k = 1; k <= 2; k++) {
    ctx.moveTo(s.x + s.w * k / 3, s.y); ctx.lineTo(s.x + s.w * k / 3, s.y + s.h);
    ctx.moveTo(s.x, s.y + s.h * k / 3); ctx.lineTo(s.x + s.w, s.y + s.h * k / 3);
  }
  ctx.stroke();
  ctx.fillStyle = 'rgba(90,190,255,.98)';
  var hs = 3.5;
  [[s.x, s.y], [s.x + s.w, s.y], [s.x, s.y + s.h], [s.x + s.w, s.y + s.h]].forEach(function (p) {
    ctx.fillRect(p[0] - hs, p[1] - hs, hs * 2, hs * 2);
  });
  ctx.restore();
}

function cropSizeText() {
  if (!els.t_visCropSize) return;
  var s = CROP.sel;
  if (!s || s.w < 1 || s.h < 1 || !CROP.img) { els.t_visCropSize.textContent = ''; return; }
  els.t_visCropSize.textContent = Math.round(s.w / CROP.scale) + ' × ' + Math.round(s.h / CROP.scale);
}

function cropClose() {
  CROP.open = false; CROP.drag = null;
  if (els.visCrop) els.visCrop.hidden = true;
}
function cropReset() { CROP.sel = null; cropDraw(); cropSizeText(); }

function cropNorm(a, b) {
  var x1 = Math.max(0, Math.min(CROP.cssW, Math.min(a.x, b.x)));
  var y1 = Math.max(0, Math.min(CROP.cssH, Math.min(a.y, b.y)));
  var x2 = Math.max(0, Math.min(CROP.cssW, Math.max(a.x, b.x)));
  var y2 = Math.max(0, Math.min(CROP.cssH, Math.max(a.y, b.y)));
  return { x: x1, y: y1, w: x2 - x1, h: y2 - y1 };
}
function cropPos(ev) {
  var r = els.cropCanvas.getBoundingClientRect();
  return { x: ev.clientX - r.left, y: ev.clientY - r.top };
}

function cropApply() {
  var s = CROP.sel, im = CROP.img;
  if (!s || !im) { visMsg(T('visCropSmall')); return; }
  var sw = Math.round(s.w / CROP.scale), sh = Math.round(s.h / CROP.scale);
  if (sw < 8 || sh < 8) { visMsg(T('visCropSmall')); return; }
  var sx = Math.max(0, Math.round(s.x / CROP.scale)), sy = Math.max(0, Math.round(s.y / CROP.scale));
  sw = Math.max(1, Math.min(sw, im.naturalWidth - sx));
  sh = Math.max(1, Math.min(sh, im.naturalHeight - sy));
  var cv = document.createElement('canvas');
  cv.width = sw; cv.height = sh;
  cv.getContext('2d').drawImage(im, sx, sy, sw, sh, 0, 0, sw, sh);
  var url = '';
  try { url = cv.toDataURL('image/png'); } catch (e) { url = ''; }
  if (!url || url.indexOf('data:image') !== 0) { visMsg(T('visCropFail')); return; }
  var it = VIS.list[VIS.idx];
  if (!it || it.t !== 'img') { visMsg(T('visCropNone')); return; }
  it.d = url;
  VIS.result = null;
  visPersist();
  visRefreshView();
  cropClose();
  visMsg(T('visCropDone').replace('{w}', String(sw)).replace('{h}', String(sh)));
}

function wireCrop() {
  if (!els.cropCanvas) return;
  els.cropCanvas.addEventListener('mousedown', function (ev) {
    if (ev.button !== 0) return;
    ev.preventDefault();
    CROP.drag = cropPos(ev);
    CROP.sel = { x: CROP.drag.x, y: CROP.drag.y, w: 0, h: 0 };
    cropDraw(); cropSizeText();
  });
  window.addEventListener('mousemove', function (ev) {
    if (!CROP.open || !CROP.drag) return;
    CROP.sel = cropNorm(CROP.drag, cropPos(ev));
    cropDraw(); cropSizeText();
  });
  window.addEventListener('mouseup', function () {
    if (!CROP.drag) return;
    CROP.drag = null;
    if (CROP.sel && (CROP.sel.w < 3 || CROP.sel.h < 3)) { CROP.sel = null; cropDraw(); cropSizeText(); }
  });
  document.addEventListener('keydown', function (ev) {
    if (CROP.open && ev.key === 'Escape') { ev.preventDefault(); cropClose(); }
  });
  if (els.btn_crop_reset) els.btn_crop_reset.onclick = cropReset;
  if (els.btn_crop_cancel) els.btn_crop_cancel.onclick = cropClose;
  if (els.btn_crop_ok) els.btn_crop_ok.onclick = cropApply;
  if (els.visCrop) els.visCrop.addEventListener('mousedown', function (ev) {
    if (ev.target === els.visCrop) cropClose();
  });
}

function visRemoveCurrent() { visRemoveAt(VIS.idx); }

function visRemoveAt(i) {
  if (i < 0 || i >= VIS.list.length) return;
  VIS.list.splice(i, 1);
  if (VIS.idx >= VIS.list.length) VIS.idx = Math.max(0, VIS.list.length - 1);
  VIS.anchor = -1;
  if (VIS.sel) VIS.sel.clear();
  VIS.result = null;
  visMsg('');
  visPersist();
  if (!VIS.list.length) {
    visRefreshView();
    G.board = newBoard(); G.moves = []; paint();
    if (els.visInput) els.visInput.focus();
    return;
  }
  visRefreshView();
  var it = VIS.list[VIS.idx];
  if (it.t === 'code') visShowMoves(it.moves);
}

function visRemoveSelected() {
  var sel = VIS.sel && VIS.sel.size ? Array.from(VIS.sel) : [];
  if (!sel.length) { visMsg(T('visNoSel')); return; }
  var n = sel.length;
  sel.sort(function (a, b) { return b - a; }).forEach(function (i) {
    if (i >= 0 && i < VIS.list.length) VIS.list.splice(i, 1);
  });
  VIS.sel = null; VIS.anchor = -1;
  if (VIS.idx >= VIS.list.length) VIS.idx = Math.max(0, VIS.list.length - 1);
  VIS.result = null;
  visMsg(T('visDelDone').replace('{n}', String(n)));
  visPersist();
  if (!VIS.list.length) {
    visRefreshView();
    G.board = newBoard(); G.moves = []; paint();
    return;
  }
  visRefreshView();
  var it = VIS.list[VIS.idx];
  if (it && it.t === 'code') visShowMoves(it.moves);
}

function visImageExt(d) {
  var m = /^data:image\/([a-z0-9.+-]+)/i.exec(String(d || ''));
  var e = m ? m[1].toLowerCase() : 'png';
  if (e === 'jpeg' || e === 'jpg') e = 'jpg';
  else if (e === 'svg+xml') e = 'svg';
  else if (e.indexOf('+') >= 0) e = 'png';
  return e;
}

function visOpenImage(i) {
  var it = VIS.list[i];
  if (!it || it.t !== 'img' || !it.d) return false;
  var ext = visImageExt(it.d);
  if (HOST) {
    tellHost({ type: 'openImage', idx: i + 1, ext: ext, data: it.d });
    return true;
  }
  try {
    var a = document.createElement('a');
    a.href = it.d;
    a.download = 'gomoku-vision-' + (i + 1) + '.' + ext;
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
  } catch (e) { return false; }
  return true;
}

function visCopyImage(idx) {
  var it = (typeof idx === 'number' && VIS.list[idx]) ? VIS.list[idx] : null;
  if (!it && VIS.sel && VIS.sel.size) {
    var first = Array.from(VIS.sel).sort(function (a, b) { return a - b; })[0];
    it = VIS.list[first] || null;
  }
  if (!it) it = VIS.list[VIS.idx];
  if (!it || it.t !== 'img') { visMsg(T('visCopyFail')); return; }
  var im = new Image();
  im.onload = function () {
    try {
      var cv = document.createElement('canvas');
      cv.width = im.naturalWidth; cv.height = im.naturalHeight;
      cv.getContext('2d').drawImage(im, 0, 0);
      cv.toBlob(function (blob) {
        if (!blob) { visMsg(T('visCopyFail')); return; }
        try {
          navigator.clipboard.write([new ClipboardItem({ 'image/png': blob })])
            .then(function () { visMsg(T('visCopied')); })
            .catch(function () { visMsg(T('visCopyFail')); });
        } catch (e) { visMsg(T('visCopyFail')); }
      }, 'image/png');
    } catch (e) { visMsg(T('visCopyFail')); }
  };
  im.src = it.d;
}

function visRenderDrawer() {
  if (!els.vdList || !els.visDrawer || els.visDrawer.hidden) return;
  els.vdList.textContent = '';
  var sel = VIS.sel || new Set();
  var selMode = !!(els.btn_vd_sel && els.btn_vd_sel.classList.contains('accent'));
  VIS.list.forEach(function (it, i) {
    var d = document.createElement('button');
    d.type = 'button';
    d.setAttribute('data-idx', String(i));
    d.className = 'vd-item' + (i === VIS.idx ? ' sel' : '') + (sel.has(i) ? ' chk' : '');
    if (it.t === 'img') {
      var im = document.createElement('img');
      im.src = it.d; im.alt = '';
      d.appendChild(im);
    } else {
      var c = document.createElement('span');
      c.className = 'vd-code';
      c.textContent = it.code;
      d.appendChild(c);
    }
    var n = document.createElement('span');
    n.className = 'idx';
    n.textContent = String(i + 1);
    d.appendChild(n);
    var chk = document.createElement('span');
    chk.className = 'vd-chk';
    chk.textContent = '✓';
    d.appendChild(chk);
    var del = document.createElement('span');
    del.className = 'vd-del';
    del.textContent = '✕';
    del.title = T('visDelTitle');
    del.onclick = function (ev) { ev.stopPropagation(); visRemoveAt(i); };
    d.appendChild(del);
    d.onclick = function (ev) { visItemClick(ev, i); };

    d.ondblclick = function (ev) { ev.preventDefault(); ev.stopPropagation(); visOpenImage(i); };
    if (it.t === 'img') d.title = T('visOpenTip');
    d.oncontextmenu = function (ev) {
      ev.preventDefault();
      ev.stopPropagation();
      visShowMenu(ev, [
        [T('visSel') + (sel.has(i) ? ' ✓' : ''), false, function () {
          var s = visSelSet();
          if (s.has(i)) s.delete(i); else { s.add(i); VIS.anchor = i; }
          visRenderDrawer();
        }],
        [T('visSelAll'), false, function () {
          var s = visSelSet();
          VIS.list.forEach(function (_, k) { s.add(k); });
          visRenderDrawer();
        }],

        [T('visOpenApp'), false, function () { visOpenImage(i); }],
        [T('visCopy'), false, function () { visCopyImage(i); }],
        [T('visDelSel'), true, function () {
          var s = visSelSet();
          s.clear(); s.add(i);
          visRemoveSelected();
        }],
      ]);
    };
    d._selMode = selMode;
    els.vdList.appendChild(d);
  });
  if (els.vdCount) els.vdCount.textContent = String(VIS.list.length);
}

function visItemClick(ev, i) {
  var sel = visSelSet();
  var selMode = !!(els.btn_vd_sel && els.btn_vd_sel.classList.contains('accent'));
  if (ev.shiftKey && VIS.anchor >= 0) {
    var lo = Math.min(VIS.anchor, i), hi = Math.max(VIS.anchor, i);
    for (var k = lo; k <= hi; k++) sel.add(k);
  } else if (ev.ctrlKey || ev.metaKey || selMode) {
    if (sel.has(i)) sel.delete(i);
    else { sel.add(i); VIS.anchor = i; }
  } else {
    if (sel.size) sel.clear();
    VIS.anchor = i;
    if (VIS.idx !== i) VIS.idx = i;
  }
  visRefreshView();
}

function visShowMenu(ev, items) {
  var m = els.ctxMenu;
  if (!m) return;
  m.innerHTML = '';
  items.forEach(function (it) {
    var b = document.createElement('button');
    b.type = 'button';
    b.textContent = it[0];
    if (it[1]) b.className = 'danger';
    b.onclick = function (e) { e.stopPropagation(); closeCtx(); it[2](); };
    m.appendChild(b);
  });
  m.hidden = false;
  var w = m.offsetWidth, h = m.offsetHeight;
  m.style.left = Math.max(6, Math.min(ev.clientX, window.innerWidth - w - 6)) + 'px';
  m.style.top = Math.max(6, Math.min(ev.clientY, window.innerHeight - h - 6)) + 'px';
}

function visAddFiles(files) {
  var arr = [].slice.call(files || []);
  if (!arr.length) return;
  visMakeRoom();
  var pending = Math.min(arr.length, VIS_LIST_MAX), done = 0, firstAt = VIS.list.length;
  arr.slice(0, pending).forEach(function (f) {
    var rd = new FileReader();
    rd.onload = function () {
      visMakeRoom();
      VIS.list.push({ t: 'img', d: String(rd.result || '') });
      if (++done === pending) {
        VIS.idx = firstAt;
        if (VIS.idx >= VIS.list.length) VIS.idx = VIS.list.length - 1;
        visPersist();
        visRefreshView();
        visMsg('');
      }
    };
    rd.readAsDataURL(f);
  });
}

var VIS_REC_TO = 12000;
function visClearWatchdog() { if (VIS.wd) { clearTimeout(VIS.wd); VIS.wd = 0; } }
function visArmWatchdog() {
  visClearWatchdog();
  VIS.wd = setTimeout(function () {
    VIS.wd = 0;
    if (!VIS.busy) return;
    VIS.busy = false; VIS.queued = false;
    if (els.btn_vis_rec) els.btn_vis_rec.disabled = false;
    if (HOST) tellHost({ type: 'status', text: 'VIS timeout ' + VIS_REC_TO + 'ms retry=' + VIS.retry });
    var it = VIS.list[VIS.idx];
    if (it && it.t === 'img' && VIS.retry < 1) {
      VIS.retry++;
      visMsg(T('visRetry'));
      visRecognize();
    } else {
      visMsg(T('visTimeout'));
    }
  }, VIS_REC_TO);
}

function visRecognize() {
  var it = VIS.list[VIS.idx];
  if (!it) { visMsg(T('visNone')); return; }
  if (it.t === 'code') {
    visShowMoves(it.moves);
    var b = 0, w = 0;
    it.moves.forEach(function (m) { if (m[2] === 1) b++; else w++; });
    visMsg(T('visOk').replace('{b}', String(b)).replace('{w}', String(w)));
    return;
  }
  if (VIS.busy) { VIS.queued = true; return; }
  VIS.busy = true;
  VIS.seq++;
  VIS.reqSeq = VIS.seq;
  visArmWatchdog();
  if (els.btn_vis_rec) els.btn_vis_rec.disabled = true;
  visMsg(T('visWorking'));

  tellHost({ type: 'visRecognize', mode: 'image', data: it.d, seq: VIS.reqSeq,
             recog: visRcSnapshot() });
}

function visRecognizeDone() {
  var was = VIS.busy;
  VIS.busy = false;
  VIS.retry = 0;
  visClearWatchdog();
  if (els.btn_vis_rec) els.btn_vis_rec.disabled = false;
  if (was && VIS.queued) { VIS.queued = false; visAutoRecognize(); }
}

function visHandleResult(m) {
  visRecognizeDone();
  if (typeof m.seq === 'number' && m.seq !== VIS.seq) return;
  var r = m.result || {};
  if (!r.ok) { visMsg(T('visBad') + (r.err ? ' (' + r.err + ')' : '')); return; }
  var bl = r.black || [], wh = r.white || [];
  if (!bl.length && !wh.length) {
    if (VIS.result) { VIS.result = null; visShowMoves([]); }
    visMsg(T('visNoStones'));
    return;
  }
  VIS.result = { black: bl, white: wh };
  visShowResult(r);
  var msg = (r.suspect ? T('visSuspect') : '') + (r.partial ? T('visPartial') : '') +
            T('visOk').replace('{b}', String(bl.length)).replace('{w}', String(wh.length));
  var it = VIS.list[VIS.idx];
  if (it && it.t === 'img' && it.w && Math.min(it.w, it.h) < 320) {
    msg += ' ' + T('visLowRes').replace('{w}', String(it.w)).replace('{h}', String(it.h));
  }
  visMsg(msg);
  visFillGuide();

  if (visGate()) visMsg(T('visCountBad')
    .replace('{b}', String(bl.length)).replace('{w}', String(wh.length)));
  else if (VIS.vc && VIS.gateBad) visMsg(T('visVcPass')
    .replace('{b}', String(bl.length)).replace('{w}', String(wh.length)));
}

function visLoadPractice() {
  if (!VIS.result) { visMsg(T('visNone')); return; }
  if (visGate()) { visMsg(T('visCountBad')
    .replace('{b}', String(visCounts().b)).replace('{w}', String(visCounts().w))); return; }
  if (HOST) {
    tellHost({ type: 'visToTrainer', payload: { src: 'vis', black: VIS.result.black, white: VIS.result.white, vc: !!VIS.vc } });
    visMsg(T('visLoaded'));
  } else {
    try { localStorage.setItem('gbcalc.vis.pending', JSON.stringify({ black: VIS.result.black, white: VIS.result.white, vc: !!VIS.vc })); } catch (e) {}
    window.open('calc.html');
  }
}

function visCounts() {
  var b = 0, w = 0;
  for (var y = 0; y < N; y++)
    for (var x = 0; x < N; x++) {
      if (G.board[y][x] === 1) b++;
      else if (G.board[y][x] === 2) w++;
    }
  return { b: b, w: w };
}

function visSyncResult() {
  var mv = [], bl = [], wh = [];
  for (var y = 0; y < N; y++)
    for (var x = 0; x < N; x++) {
      var v = G.board[y][x];
      if (!v) continue;
      mv.push({ x: x, y: y, c: v });
      if (v === 1) bl.push({ x: x, y: y }); else wh.push({ x: x, y: y });
    }
  G.moves = mv;
  VIS.result = { black: bl, white: wh };
  visFillGuide();
  visUpdateCode();
  visGate();
}

function visEditHint(t) { visMsg(t); }

function visFillGuide() {
  if (!els.btn_ve_fillb || !els.btn_ve_fillw) return;
  var c = visCounts();

  var canB = VIS.vc ? true : (c.b <= c.w);
  var canW = VIS.vc ? true : (c.w < c.b);
  els.btn_ve_fillb.disabled = !canB;
  els.btn_ve_fillw.disabled = !canW;
  els.btn_ve_fillb.classList.toggle('accent', canB);
  els.btn_ve_fillw.classList.toggle('accent', canW);
  if (VIS.edit && !VIS.vc && !VIS.pick) {
    if (c.w < c.b) visEditHint(T('veFillGuideW').replace('{d}', String(c.b - c.w)));
    else if (c.b < c.w) visEditHint(T('veFillGuideB').replace('{d}', String(c.w - c.b)));
  }
}

function visEditExitPick() {
  VIS.pick = null; VIS.delPts = []; VIS.swapSel = null; VIS.ghosts = []; G.missRings = [];

  if (els.btn_ve_addb) els.btn_ve_addb.classList.remove('sel-b');
  if (els.btn_ve_addw) els.btn_ve_addw.classList.remove('sel-w');
  paint();
}

function visEditToggle() {
  VIS.edit = !VIS.edit;
  if (!VIS.edit) VIS.undoStack = [];
  if (!VIS.edit) { VIS.addOpen = false; if (els.btn_ve_add) els.btn_ve_add.classList.remove('add-on'); }
  if (els.visEditBar) els.visEditBar.hidden = !VIS.edit;
  if (els.btn_vis_edit) els.btn_vis_edit.classList.toggle('accent', VIS.edit);
  if (els.veAddKeys) els.veAddKeys.hidden = true;
  if (VIS.edit) {
    var c = visCounts();

    visEditHint(VIS.vc ? T('visVcEditTip')
      : T('veEditOn') + ' · ' + T('visOk').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
  } else {
    visEditHint('');
    visEditExitPick();
  }
  paint();
}

function visEditSwap() {
  if (VIS.pick === 'swap') { visEditExitPick(); visEditHint(T('veEditOn')); return; }
  VIS.pick = 'swap'; VIS.swapSel = null; VIS.delPts = []; VIS.ghosts = []; G.missRings = [];
  visEditHint(T('veSwapHint'));
  paint();
}

function visEditPick(kind) {

  var c0 = visCounts();
  if (!VIS.vc) {
    if (kind === 'fillb' && c0.b > c0.w) { visEditHint(T('veFillBFull')); visFillGuide(); return; }
    if (kind === 'fillw' && c0.w >= c0.b) { visEditHint(T('veFillWFull')); visFillGuide(); return; }
  }
  VIS.pick = kind; VIS.delPts = []; VIS.swapSel = null; VIS.ghosts = []; G.missRings = [];

  if (els.btn_ve_addb) els.btn_ve_addb.classList.toggle('sel-b', kind === 'addb');
  if (els.btn_ve_addw) els.btn_ve_addw.classList.toggle('sel-w', kind === 'addw');
  visEditHint(kind === 'del' ? T(VIS.vc ? 'veDelVcHint' : 'veDelHint')
    : kind === 'fillb' ? T(VIS.vc ? 'veFillVcHint' : 'veFillBHint')
    : kind === 'fillw' ? T(VIS.vc ? 'veFillVcHint' : 'veFillWHint')
    : kind === 'addb' ? T('veAddBHint') : T('veAddWHint'));
  paint();
}

function visAddToggle() {
  VIS.addOpen = !VIS.addOpen;
  if (els.btn_ve_add) els.btn_ve_add.classList.toggle('add-on', VIS.addOpen);
  if (els.veAddKeys) els.veAddKeys.hidden = !VIS.addOpen;
  if (VIS.addOpen) visEditPick('addb');
  else if (VIS.pick === 'addb' || VIS.pick === 'addw') visEditExitPick();
}

function visSnapPush() {
  if (!VIS.edit) return;
  VIS.undoStack.push(G.board.map(function (row) { return row.slice(); }));
  if (VIS.undoStack.length > 100) VIS.undoStack.shift();
}

function visUndo() {
  if (!VIS.edit || !VIS.undoStack.length) {
    if (VIS.edit) visEditHint(T('veUndoNone'));
    return;
  }
  G.board = VIS.undoStack.pop();
  VIS.ghosts = []; VIS.delPts = []; VIS.swapSel = null; G.missRings = [];
  visSyncResult();
  var c = visCounts();
  visEditHint(T('veEdited').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
  paint();
}

function visGate() {
  var c = visCounts();
  var bad = (c.w > c.b) || (c.b - c.w > 1);
  VIS.gateBad = bad;
  if (VIS.vc) bad = false;
  if (els.btn_vis_load) els.btn_vis_load.disabled = bad;
  return bad;
}

function visVcToggle() {
  VIS.vc = !VIS.vc;
  if (els.btn_vis_vc) els.btn_vis_vc.classList.toggle('accent', VIS.vc);
  visGate();
  visFillGuide();

  visMsg(T(VIS.vc ? 'visVcEditTip' : 'visVcOff'));
}

function visGhostsCommit() {
  var gs = VIS.ghosts || [];
  VIS.ghosts = [];
  if (gs.length < 2) { paint(); return; }
  visSnapPush();
  gs.forEach(function (p) { G.board[p.y][p.x] = p.c; });
  visSyncResult();
  var c = visCounts();
  visEditHint(T('veEdited').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
  paint();
}

function visBoardClick(ev) {
  if (!VIS.edit || !VIS.pick) return;
  var rect = els.board.getBoundingClientRect();
  var g = geom();
  var hit = cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
  var x = hit ? hit.x : -1, y = hit ? hit.y : -1;
  var inside = x >= 0 && y >= 0 && x < N && y < N;

  if (VIS.pick === 'addb' || VIS.pick === 'addw') {
    var startC = (VIS.pick === 'addb') ? 1 : 2;
    if (!inside) { visGhostsCommit(); return; }
    if (G.board[y][x]) return;
    var gs = VIS.ghosts;
    if (gs.length >= 2) {
      visGhostsCommit();
      if (!G.board[y][x]) { VIS.ghosts = [{ x: x, y: y, c: startC }]; visEditHint(T('veGhost2')); }
      paint();
      return;
    }
    if (gs.length === 1 && gs[0].x === x && gs[0].y === y) { VIS.ghosts = []; paint(); return; }
    gs.push({ x: x, y: y, c: gs.length ? (3 - startC) : startC });
    visEditHint(gs.length === 1
      ? T('veGhost1').replace('{c}', startC === 1 ? T('veGhostB') : T('veGhostW'))
      : T('veGhost2'));
    paint();
    return;
  }

  if (!inside) return;

  if (VIS.pick === 'fillb' || VIS.pick === 'fillw') {
    if (G.board[y][x]) return;
    var fc = (VIS.pick === 'fillb') ? 1 : 2;
    var fc0 = visCounts();

    if (!VIS.vc) {
      if (fc === 1 && fc0.b > fc0.w) { visEditHint(T('veFillBFull')); visFillGuide(); return; }
      if (fc === 2 && fc0.w >= fc0.b) { visEditHint(T('veFillWFull')); visFillGuide(); return; }
    }
    visSnapPush();
    G.board[y][x] = fc;
    visSyncResult();
    var fc1 = visCounts();
    visEditHint(T('veEdited').replace('{b}', String(fc1.b)).replace('{w}', String(fc1.w)));
    paint();
    return;
  }

  if (VIS.pick === 'del') {
    if (!G.board[y][x]) return;
    var col = G.board[y][x];

    if (VIS.vc) {
      visSnapPush();
      G.board[y][x] = 0;
      visSyncResult(); VIS.delPts = []; G.missRings = [];
      var cvc = visCounts();
      visEditHint(T('veDelDone').replace('{x}', '1').replace('{b}', String(cvc.b)).replace('{w}', String(cvc.w)));
      paint();
      return;
    }
    var cnt0 = visCounts();

    var singleOk = (col === 1) ? (cnt0.b === cnt0.w + 1) : (cnt0.b === cnt0.w);
    var dup = -1;
    for (var i = 0; i < VIS.delPts.length; i++)
      if (VIS.delPts[i].x === x && VIS.delPts[i].y === y) dup = i;
    if (dup >= 0) { VIS.delPts.splice(dup, 1); G.missRings = VIS.delPts.slice(); paint(); return; }
    if (VIS.delPts.length && G.board[VIS.delPts[0].y][VIS.delPts[0].x] !== col) {

      visSnapPush();
      G.board[VIS.delPts[0].y][VIS.delPts[0].x] = 0;
      G.board[y][x] = 0;
      visSyncResult(); VIS.delPts = []; G.missRings = [];
      var c = visCounts();
      visEditHint(T('veDelDone').replace('{x}', '2').replace('{b}', String(c.b)).replace('{w}', String(c.w)));
      paint();
      return;
    }
    if (singleOk) {
      visSnapPush();
      G.board[y][x] = 0;
      visSyncResult(); VIS.delPts = []; G.missRings = [];
      var c1 = visCounts();
      visEditHint(T('veDelDone').replace('{x}', '1').replace('{b}', String(c1.b)).replace('{w}', String(c1.w)));
      paint();
      return;
    }
    VIS.delPts = [{ x: x, y: y }];
    G.missRings = VIS.delPts.slice();
    visEditHint(T('veDelPair'));
    paint();
    return;
  }

  if (VIS.pick === 'swap') {
    if (!G.board[y][x]) return;
    var col2 = G.board[y][x];
    if (!VIS.swapSel) {
      VIS.swapSel = { x: x, y: y };
      visEditHint(T('veSwapNext'));
      paint();
      return;
    }
    if (VIS.swapSel.x === x && VIS.swapSel.y === y) { VIS.swapSel = null; paint(); return; }
    var s = VIS.swapSel, sc = G.board[s.y][s.x];
    if (sc === col2) { VIS.swapSel = { x: x, y: y }; paint(); return; }
    visSnapPush();
    G.board[s.y][s.x] = col2;
    G.board[y][x] = sc;
    visSyncResult();
    VIS.swapSel = null;
    var c3 = visCounts();
    visEditHint(T('veSwapDone').replace('{b}', String(c3.b)).replace('{w}', String(c3.w)));
    paint();
    return;
  }
}

function visBoardCtx(ev) {
  if (!VIS.edit) return;
  ev.preventDefault();
  ev.stopPropagation();
  visShowMenu(ev, [
    [T('veSwap'), false, visEditSwap],
    [T('veDel'), false, function () { visEditPick('del'); }],
    [T('veFillB'), false, function () { visEditPick('fillb'); }],
    [T('veFillW'), false, function () { visEditPick('fillw'); }],
    [T('veAdd'), false, function () {
      VIS.addOpen = true;
      if (els.btn_ve_add) els.btn_ve_add.classList.add('add-on');
      if (els.veAddKeys) els.veAddKeys.hidden = false;
      visEditHint(T('veAddBHint') + ' / ' + T('veAddWHint'));
    }],
    [T('veUndo'), false, visUndo],
  ]);
}

function bootVis() {
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    if (st && (st.theme === 'light' || st.theme === 'dark' || st.theme === 'custom')) S.theme = st.theme;
    if (st && (st.customBase === 'light' || st.customBase === 'dark')) S.customBase = st.customBase;
    if (st && st.lang) S.lang = (st.lang === 'en') ? 'en' : 'zh';
    if (st && st.boardColor) S.boardColor = st.boardColor;
    if (st && st.pageBgColor) S.pageBgColor = st.pageBgColor;
    if (st && st.customColors) S.customColors = st.customColors;
    if (st && st.cssVars) { S.cssVars = st.cssVars; applyColorVars(st.cssVars); }
    if (st && st.uiFont) S.uiFont = st.uiFont;
  } catch (e) {}
  applyFontVars();
  try { applyColors(); } catch (eVS) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('vis');
  document.title = T('visTitle');
  grab();
  if (!G.board) G.board = newBoard();
  els.visPane.hidden = false;
  els.btn_vis_upload.onclick = function () { els.file_vis.click(); };
  els.file_vis.onchange = function () {
    visAddFiles(els.file_vis.files);
    els.file_vis.value = '';
  };
  els.btn_vis_shot.onclick = visTakeShot;

  if (els.btn_vis_crop) els.btn_vis_crop.onclick = cropOpen;
  wireCrop();
  els.btn_vis_prev.onclick = function () { if (VIS.idx > 0) { VIS.idx--; visRefreshView(); } };
  els.btn_vis_next.onclick = function () { if (VIS.idx < VIS.list.length - 1) { VIS.idx++; visRefreshView(); } };

  if (els.visImg) {
    els.visImg.ondblclick = function () { visOpenImage(VIS.idx); };
    els.visImg.title = T('visOpenTip');
  }
  els.btn_vis_rec.onclick = visRecognize;
  if (els.btn_vis_rc) els.btn_vis_rc.onclick = visRcToggle;
  els.btn_vis_load.onclick = visLoadPractice;
  if (els.btn_vis_vc) els.btn_vis_vc.onclick = visVcToggle;

  els.btn_vis_del.onclick = visRemoveCurrent;

  els.visPos.onclick = function () {
    if (!els.visDrawer) return;
    els.visDrawer.hidden = !els.visDrawer.hidden;
    visRenderDrawer();
  };
  if (els.btn_vd_close) els.btn_vd_close.onclick = function () {
    if (els.visDrawer) els.visDrawer.hidden = true;
  };

  if (els.btn_vd_sel) els.btn_vd_sel.onclick = function () {
    var on = els.btn_vd_sel.classList.toggle('accent');
    els.btn_vd_sel.textContent = on ? T('visSelOn') : T('visSelOff');
    visMsg(on ? T('visSelTip') : '');
  };
  if (els.btn_vd_all) els.btn_vd_all.onclick = function () {
    var sel = visSelSet();
    VIS.list.forEach(function (_, i) { sel.add(i); });
    visRenderDrawer();
    visMsg(T('visSelTip'));
  };
  if (els.btn_vd_del) els.btn_vd_del.onclick = visRemoveSelected;

  if (els.btn_vis_edit) els.btn_vis_edit.onclick = visEditToggle;
  if (els.btn_ve_swap) els.btn_ve_swap.onclick = visEditSwap;
  if (els.btn_ve_del) els.btn_ve_del.onclick = function () { visEditPick('del'); };
  if (els.btn_ve_add) els.btn_ve_add.onclick = function () { visAddToggle(); };
  if (els.btn_ve_addb) els.btn_ve_addb.onclick = function () { visEditPick('addb'); };
  if (els.btn_ve_addw) els.btn_ve_addw.onclick = function () { visEditPick('addw'); };
  if (els.btn_ve_undo) els.btn_ve_undo.onclick = function () { visUndo(); };

  document.addEventListener('keydown', function (e) {
    if (!(e.ctrlKey || e.metaKey) || String(e.key).toLowerCase() !== 'z') return;
    if (!VIS.edit) return;
    var t = e.target;
    if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA')) return;
    e.preventDefault();
    visUndo();
  });

  if (els.btn_ve_fillb) els.btn_ve_fillb.onclick = function () { visEditPick('fillb'); };
  if (els.btn_ve_fillw) els.btn_ve_fillw.onclick = function () { visEditPick('fillw'); };

  if (els.btn_vis_codecopy) {
    els.btn_vis_codecopy.onclick = function () {
      var txt = els.visCode ? els.visCode.value : '';
      if (!txt) return;
      var done = function () { visMsg(T('visCodeCopied')); };
      var legacy = function () {
        try {
          els.visCode.removeAttribute('readonly');
          els.visCode.select();
          document.execCommand('copy');
          els.visCode.setAttribute('readonly', '');
          window.getSelection && window.getSelection().removeAllRanges();
        } catch (e) {}
        done();
      };
      if (navigator.clipboard && navigator.clipboard.writeText)
        navigator.clipboard.writeText(txt).then(done, legacy);
      else legacy();
    };
  }
  els.board.addEventListener('click', visBoardClick);
  els.board.addEventListener('contextmenu', visBoardCtx);

  bindBoardHover();

  document.addEventListener('click', function (e) {
    if (els.ctxMenu && !els.ctxMenu.hidden && !els.ctxMenu.contains(e.target)) closeCtx();
  });
  document.addEventListener('contextmenu', function (e) {
    if (e.defaultPrevented) return;
    var onItem = !!(e.target && e.target.closest && e.target.closest('#ctxMenu'));
    if (els.ctxMenu && !els.ctxMenu.hidden && !onItem) closeCtx();
  });

  if (els.visDrawer) els.visDrawer.addEventListener('click', function (ev) {
    var t = ev.target;
    if (t === els.visDrawer || t === els.vdList || (t && t.id === 't_vdTip')) {
      els.file_vis.click();
    }
  });
  document.addEventListener('keydown', function (ev) {
    if (ev.key === 'Escape') {
      if (els.ctxMenu && !els.ctxMenu.hidden) closeCtx();
      if (VIS.edit && VIS.pick) { visEditExitPick(); visEditHint(T('veEditOn')); return; }
      if (els.visDrawer && !els.visDrawer.hidden) { els.visDrawer.hidden = true; }
      return;
    }

    if ((ev.ctrlKey || ev.metaKey) && (ev.key === 'a' || ev.key === 'A') &&
        els.visDrawer && !els.visDrawer.hidden &&
        document.activeElement !== els.visInput) {
      ev.preventDefault();
      var sel = visSelSet();
      VIS.list.forEach(function (_, i) { sel.add(i); });
      visRenderDrawer();
    }
  });

  window.addEventListener('resize', function () { fitFont(); layoutBoard(); });
  if (window.ResizeObserver) {
    new ResizeObserver(function () { fitFont(); layoutBoard(); }).observe(els.boardWrap);
  }

  els.visInput.addEventListener('paste', function (ev) {
    var items = (ev.clipboardData && ev.clipboardData.items) || [];
    var hit = null;
    for (var i = 0; i < items.length; i++) {
      if (items[i] && items[i].type && items[i].type.indexOf('image/') === 0) { hit = items[i]; break; }
    }
    if (hit) {
      ev.preventDefault();
      var f = hit.getAsFile();
      if (!f) return;
      var rd = new FileReader();
      rd.onload = function () {
        if (visAddImage(String(rd.result || ''), true)) visMsg('');
        else visMsg(T('visNone'));
      };
      rd.readAsDataURL(f);
      return;
    }
    var txt = ev.clipboardData ? ev.clipboardData.getData('text') : '';
    if (txt && txt.trim()) {
      ev.preventDefault();
      var cur = VIS.list[VIS.idx];
      visAddCode(txt, cur && cur.t === 'code' ? 'replace' : undefined);
    }
  });
  els.visInput.addEventListener('keydown', function (ev) {
    if (ev.key !== 'Enter') return;
    ev.preventDefault();
    var txt = els.visInput.value;
    if (!txt.trim()) return;
    var cur = VIS.list[VIS.idx];
    visAddCode(txt, cur && cur.t === 'code' ? 'replace' : undefined);
  });

  document.addEventListener('paste', function (ev) {
    if (document.activeElement === els.visInput) return;
    var items = (ev.clipboardData && ev.clipboardData.items) || [];
    var hit = null;
    for (var i = 0; i < items.length; i++) {
      if (items[i] && items[i].type && items[i].type.indexOf('image/') === 0) { hit = items[i]; break; }
    }
    if (!hit) return;
    ev.preventDefault();
    var f = hit.getAsFile();
    if (!f) return;
    var rd = new FileReader();
    rd.onload = function () {
      if (visAddImage(String(rd.result || ''), true)) visMsg('');
      else visMsg(T('visNone'));
    };
    rd.readAsDataURL(f);
  });

  visRestore(function () {
    visRefreshView();
    layoutBoard();
    visLayout();
    refreshUI();
  });
  visRefreshView();
  layoutBoard();
  visLayout();
  refreshUI();

  function visTakeShot() {
    visMsg(T('visShotBusy'));
    tellHost({ type: 'visShot' });
  }

  function onVisHostMsg(ev) {
    var m = ev.data; if (!m) return;
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSV) {} return; }
    if (m.type === 'visShotData') { visAddImage(m.data, true); visMsg(''); }
    else if (m.type === 'visShotFail') visMsg(T('visShotFail'));
    else if (m.type === 'visShotCancel') visMsg('');
    else if (m.type === 'visResult') visHandleResult(m);
    else if (m.type === 'visRecog') visRcFill(m.recog);
    else if (m.type === 'uiTheme') {
      S.theme = (m.theme === 'light') ? 'light' : 'dark';
      document.body.setAttribute('data-theme', S.theme);
      if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }
      paint();
    }
  }

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onVisHostMsg(ev); } finally { tellHostDefer = false; }
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  }
  applyLang();
  bootDone();
}

function openVisWindow() {
  if (HOST) { tellHost({ type: 'openVis' }); return true; }
  var w = window.open('calc.html?vis=1', 'gb_vis');
  return !!w;
}

function pageBgHex() {
  var c = getComputedStyle(document.body).backgroundColor;
  if (!c || c === 'transparent' || /rgba\(\s*0,\s*0,\s*0,\s*0\s*\)/.test(c)) {
    c = getComputedStyle(document.documentElement).backgroundColor;
  }
  var m = /rgba?\((\d+),\s*(\d+),\s*(\d+)/.exec(c || '');
  if (!m) return '';
  function h(n) { return ('0' + (+n).toString(16)).slice(-2); }
  return '#' + h(m[1]) + h(m[2]) + h(m[3]);
}

// ---- Review and analyze (?rva=1): standalone review board + per-move engine analysis ----
// User requirement: no history / recite-review chooser; the left side has a win-rate bar chart / curve (optional), Analyze target (Black / White / Both),
// analysis time 1-100 s per move, which move to start from, show win rate or eval; stones carry win rate below the move number.
var RVA_PREF_KEY = 'gbcalc.rva.prefs.v1';
var RVA = { mode: 'both', chart: 'bar', secs: 5, from: 1, show: 'win', label: true,
            showNum: true, res: {}, pos: {}, run: false, stop: false, geo: null,
            everRan: false, lastCompleted: false, autoTimer: 0, scrollN: 0,
            hover: 0, hoverPart: '', hoverSeries: '', _hoverKey: '',
            anaOpen: false, statusText: '在棋盘上落子，然后点「开始分析」', uiLang: '',
            vA: 0, vB: 0, anaMs: 0, runStart: 0, chartWin: false, indep: false, indepAuto: false,
            logOn: true, codeOn: true, coordOn: true, hoverText: '', statusTimer: 0 };

// Restart from the original 304x712 before the height increase; Recognition Params leaves only the parameter area + mini board.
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
    calc: '计算评估', calcClose: '关闭评估', clear: '从新开始',
    export: '生成分析报告', exportTtl: '生成 Word 分析报告（每次弹出保存路径）',
    exportEmpty: '棋盘为空：先摆出局面再生成分析报告',
    exporting: '正在生成分析报告…',
    exportOk: '分析报告已保存：{p}',
    exportFail: '导出已取消或保存失败',
    prev: '上一步', next: '下一步', restart: '新建一局',
    batch: '历史与批量', batchCancel: '取消历史与批量',
    indep: '独立板块', indepCancel: '取消独立板块', histTitle: '历史与批量分析',
    rotTtl: '整体棋子顺时针旋转 90°（坐标轴不动）',
    mirrorTtl: '翻转棋子布局', shiftBtnTtl: '局面步进（整体平移一格）',
    shiftTtl: '局面平移', mvFv: '左右', mvFh: '上下', mvD1: '╲', mvD2: '╱', closeTtl: '关闭',
    mvLeftT: '整体向左平移一格', mvUpT: '整体向上平移一格',
    mvDownT: '整体向下平移一格', mvRightT: '整体向右平移一格',
    log: '分析日志', code: '局面代码', codePh: 'h8h9g7…', chartEmpty: '在棋盘上落子后开始分析',
    codeTtl: '局面代码：小写列字母 + 行号，逐手拼接',
    copyTtl: '复制局面代码 (Ctrl+C)', pasteTtl: '粘贴并载入 (Ctrl+V)',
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
    statusBoardEmpty: '棋盘还是空的：先点击棋盘摆出这盘棋',
    statusUpToDate: '已是最新：需要的棋都已经评估过（要重算请点「从新开始」）',
    statusProgress: '第 {i} / {n} 手 · 第 {k}/{t} 个 · 引擎分析中（{s} 秒）…',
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
    calc: 'Evaluate', calcClose: 'Close eval', clear: 'Restart',
    export: 'Generate report', exportTtl: 'Generate a Word analysis report (save dialog every time)',
    exportEmpty: 'The board is empty - place the game before generating a report',
    exporting: 'Preparing the analysis report…',
    exportOk: 'Report saved: {p}',
    exportFail: 'Export cancelled or failed',
    prev: 'Previous', next: 'Next', restart: 'New game',
    batch: 'History & Batch', batchCancel: 'Close history & batch',
    indep: 'Independent', indepCancel: 'Merge panels', histTitle: 'History & Batch Analysis',
    rotTtl: 'Rotate all stones 90° clockwise (grid stays fixed)',
    mirrorTtl: 'Flip stone layout', shiftBtnTtl: 'Shift the whole position by one grid',
    shiftTtl: 'Shift position', mvFv: 'L/R', mvFh: 'U/D', mvD1: '╲', mvD2: '╱', closeTtl: 'Close',
    mvLeftT: 'Shift all stones one step left', mvUpT: 'Shift all stones one step up',
    mvDownT: 'Shift all stones one step down', mvRightT: 'Shift all stones one step right',
    log: 'Analysis log', code: 'Position code', codePh: 'h8h9g7…', chartEmpty: 'Place stones, then start analysis',
    codeTtl: 'Position code: lower-case column letter + row number, one per move',
    copyTtl: 'Copy position code (Ctrl+C)', pasteTtl: 'Paste and load (Ctrl+V)',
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
    statusBoardEmpty: 'The board is empty - place the game first',
    statusUpToDate: 'Up to date - all required moves are analyzed (use "Restart" to redo)',
    statusProgress: 'Move {i}/{n} · {k}/{t} · engine analyzing ({s}s)…',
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
  // Review control bar under the board
  var bp = rvaEl('rvaPrev'); if (bp) bp.title = rvaT('prev');
  var bn = rvaEl('rvaNext'); if (bn) bn.title = rvaT('next');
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
  try { document.title = (en ? 'Review and analyze' : '复盘分析') + '（Meter Gomoku 4.52）'; } catch (e1) {}
  var ib2 = rvaEl('bpIndep');
  if (ib2) ib2.textContent = RVA.indep ? rvaT('indepCancel') : rvaT('indep');
  var htitle = rvaEl('rvaHistTitle');
  if (htitle) htitle.textContent = rvaT('histTitle');
  var bbtn = rvaEl('rvaBatchBtn');
  if (bbtn) bbtn.textContent = BATCH.open ? rvaT('batchCancel') : rvaT('batch');
  rvaSyncPane();
  if (!RVA.hover) {
    rvaStatus(RVA.run ? rvaT('statusRunning')
      : (RVA.anaOpen ? rvaT('statusAnaOpen')
      : (RVA.lastCompleted ? rvaT('statusUpToDate') : rvaT('statusInit'))));
  }
  try { if (typeof rtRender === 'function') rtRender(); } catch (eRT) {}
  if (RVA.chartWin && HOST) { try { tellHost({ type: 'chartTitle', lang: en ? 'en' : 'zh' }); } catch (eCT) {} }
  RVA.uiLang = S.lang;
}
var RVA_PANE_HTML =
  '<section class="card rva-card" id="rvaPane">' +
    '<div class="card-h rva-hd">' +
      '<span class="ttl" data-rva="title">复盘分析</span>' +
      '<span class="rva-hd-count" id="rvaCount">手数（黑 0 子　白 0 子）</span>' +
      '<button type="button" id="rvaMore" class="btn rva-more" data-rva="more">其他设置</button></div>' +
    '<div class="card-b">' +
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
      '<div class="rva-actions">' +
        '<button type="button" id="rvaRun" class="btn" data-rva="run">开始分析</button>' +
        '<button type="button" id="rvaAnaBtn" class="btn" data-rva="calc">计算评估</button>' +
        '<button type="button" id="rvaClear" class="btn" data-rva="clear">重来</button>' +
      '</div>' +
      '<div class="rva-anahost" id="rvaAnaHost"></div>' +
      '<div class="rva-chartwrap"><canvas id="rvaChart"></canvas></div>' +
      '<div class="rva-chartfoot">' +
        '<div class="rva-legend"><span class="lg"><i style="background:#7a5af8"></i><span data-rva="lgBlack">黑</span></span>' +
          '<span class="lg"><i style="background:#a4d7f5"></i><span data-rva="lgWhite">白</span></span></div>' +
        '<div class="rva-foot-mid"><span class="rva-batchbox" id="rvaBatchBox">' +
          '<button type="button" id="rvaBatchBtn" class="btn rva-more">历史与批量</button>' +
          '<button type="button" id="rvaBatchStart" class="btn rva-more" style="display:none" disabled>开始分析</button>' +
        '</span></div>' +
        '<button type="button" id="rvaDetach" class="btn rva-more">独立窗口</button></div>' +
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

// ---- Review app persistence: renju rule + board moves + analysis results (like the trainer, resume after restart) ----
var RVA_GAME_KEY = 'gbcalc.rva.game.v1';
var __rvaGameTimer = 0;
function rvaSaveGameNow() {
  if (!RVA_MODE) return;
  try {
    var o = { ts: Date.now(), rule: (+S.rule || 0), lastCompleted: !!RVA.lastCompleted,
              moves: [], res: {} };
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
  RVA.lastCompleted = !!o.lastCompleted && Object.keys(RVA.res).length > 0;
  RVA.everRan = RVA.lastCompleted;
  RVA.hover = 0; RVA.hoverText = ''; RVA.hoverPart = ''; RVA.hoverSeries = ''; RVA._hoverKey = '';
  RVA.vA = 0; RVA.vB = 0; RVA.rangeN = 0; RVA.rangeUser = false;
  return true;
}

function rvaClampSecs(v) {
  v = parseFloat(v);
  if (!(v >= 0.2)) v = 0.2;
  if (v > 100) v = 100;
  return Math.round(v * 10) / 10;   // One decimal place
}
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
  var runTxt = RVA.run ? (RVA.stop ? rvaT('stopping') : rvaT('stop'))
                       : (RVA.lastCompleted ? rvaT('resume') : rvaT('run'));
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
  var rst = rvaEl('rvaRestart');
  if (rst) rst.textContent = rvaT('restart');
}

function syncTgl(el, on) {
  if (!el) return;
  el.classList.toggle('on', !!on);
  el.setAttribute('aria-pressed', on ? 'true' : 'false');
}

function rvaFmtDur(ms) {
  ms = Math.max(0, Math.round(+ms || 0));
  var s = Math.floor(ms / 1000), m = Math.floor(s / 60);
  s %= 60;
  if (m >= 60) return Math.floor(m / 60) + ':' + ('0' + (m % 60)).slice(-2) + ':' + ('0' + s).slice(-2);
  return m + ':' + ('0' + s).slice(-2);
}
function rvaAnalyzedTo() {
  var n = rvaAllMoves().length, k = 0;
  for (var i = 1; i <= n; i++) if (RVA.res[i]) k = i;
  return k;
}
// Fixed info bar at the top of the chart: line 1 = hovered-move info (or last analyzed move when not hovering),
// line 2 shows only 'Analysis complete / Analyzing' status; no more open-window / timer hints.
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
  // Hovered / last analyzed move: Black stone violet, White stone sky blue (matching the chart colours)
  // When hovering a curve, the point belongs to one series; prefer that series' black/white colour.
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
  // Long info box at the top of the detached chart window (width follows text length)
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

// ---- Chart visible range: the slider is drawn inside the chart, showing the last 12 moves by default; detached chart up to 225 ----
var RVA_RANGE_MAX = 225;
var RVA_RANGE_DEF = 12;
// Review navigation: G.moves are the 'current placed moves', G.redo holds the backed-out moves.
// The 'whole game' in the chart / status must include redo so stepping back and forth still shows all analyzed data.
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
    // First / invalid: show the last 12 moves by default (all if fewer than 12)
    var span0 = Math.min(n, RVA_RANGE_DEF);
    RVA.vB = n;
    RVA.vA = n - span0 + 1;
    RVA.rangeUser = false;
  } else if (RVA.rangeN && n > RVA.rangeN && RVA.vB === RVA.rangeN) {
    // Originally pinned to the last move: keep following the tail as stones are added.
    // If the user has not dragged the slider, always keep the default 12 moves (so a game that started with few stones does not stay at 1 move forever).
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
// In-chart slider: two sky-blue dots; dragging either end changes the number of moves shown, dragging the middle pans.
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

// ---- Display options (move numbers / board coordinates / preview box; log and position code always shown) ----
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

// ---- Detached chart window: the main window only broadcasts snapshots, the chart window only displays / sends control commands back ----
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
  // The position after move n changes; move n-1's 'before the move' position is still valid
  for (var p in RVA.pos) if (+p >= n) delete RVA.pos[p];
}

// ---- Engine log: problem moves (sky blue) + engine thinking ----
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

// ---- Position code: copy / paste (Ctrl+C / Ctrl+V) ----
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
  RVA.lastCompleted = false;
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

// ---- Incremental analysis: place a new stone after finishing, only compute the new stone ----
function rvaMissingIndex() {
  var from = Math.max(1, Math.min(G.moves.length || 1, RVA.from | 0));
  for (var i = from; i <= G.moves.length; i++) {
    var m = G.moves[i - 1];
    if (rvaWanted(m) && !RVA.res[i]) return i;
  }
  return 0;
}
// After placing stones only prompt, do not auto-analyze: prompt 'Continue' only if there are gaps, otherwise say already up to date.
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
  // 50% yellow; higher is greener; lower is redder (hue 0=red 60=yellow 120=green)
  var t = (typeof wr === 'number' && isFinite(wr)) ? Math.max(0, Math.min(1, wr)) : 0.5;
  return 'hsl(' + (t * 120).toFixed(0) + ',92%,55%)';
}

// On stones: the win rate / eval below the move number (win rate 50% yellow, greener higher, redder lower).
// With Move # off, do not draw the number; place the win rate / score in a solid rectangle at the stone's centre (no text stroke).
function drawRvaStoneLabels(ctx, pad, gap, r) {
  if (!RVA.label || !G.moves.length) return;
  var center = !RVA.showNum;
  ctx.save();
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  ctx.lineJoin = 'round';
  // Digits must be crisp: turn off any shadow / translucency residue, and stroke a thin dark outline around white-stone digits
  ctx.shadowBlur = 0;
  ctx.shadowColor = 'rgba(0,0,0,0)';
  ctx.globalAlpha = 1;
  for (var i = 1; i <= G.moves.length; i++) {
    var d = RVA.res[i];
    if (!d) continue;
    var m = G.moves[i - 1];
    if (!rvaWanted(m)) continue;
    // The number on a stone = that mover's own win rate / score (black and white are complementary: White 35% means Black 65%)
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
    // No text outline; pick the largest font size that still fits inside the stone.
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

// ======================= Export analysis (PNG + DOCX) =======================
// Generated entirely in the front end: 1000x1000 board render (stones / move numbers / win rate or score below the number) + WordprocessingML,
// packaged as a stored ZIP (Word fully accepts uncompressed entries). The host only shows the save dialog and writes the file.
function rvaRepT(zh, en) { return (typeof S !== 'undefined' && S.lang === 'en') ? en : zh; }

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

  var showNum = true;   // Export images always carry move numbers
  var showVal = true;   // Export images always carry win rate / score
  var lastIdx = G.moves.length;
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
function rvaPrevSameIdx(i, c) {
  for (var j = i - 1; j >= 1; j--) if (G.moves[j - 1] && G.moves[j - 1].c === c) return j;
  return 0;
}
function rvaWinTxt(wr) { return (wr == null) ? '-' : (Math.round(wr * 1000) / 10).toFixed(1) + '%'; }

// ---- Official Renju 26 openings (Black 1 as origin, y positive upward; consistent with the built-in opening book Jiutian Guide v5-1.db) ----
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
// A distinct name colour for each of the 26 openings (hue; avoid the yellowish 35-80 degrees, brightened automatically in dark themes)
var RVA_OPEN_HUES = [0,12,24, 86,96,106,116,126,136,146,156,166,176,186,196,206,216,226,236,246,256,266,276, 290,310,330];
// 8 rotations / mirrors (column-major 2x2): recognised in any orientation
var RENJU_TF = [[1,0,0,1],[0,-1,1,0],[-1,0,0,-1],[0,1,-1,0],
                [-1,0,0,1],[1,0,0,-1],[0,1,1,0],[0,-1,-1,0]];
function rvaOpeningInfo(moves) {
  if (!moves || moves.length < 3) return null;
  var b1 = moves[0], w2 = moves[1], b3 = moves[2];
  if (!b1 || !w2 || !b3 || b1.c !== 1 || w2.c !== 2 || b3.c !== 1) return null;
  var u2 = w2.x - b1.x, t2 = b1.y - w2.y;   // Board y grows downward -> Renju coordinate y grows upward
  var u3 = b3.x - b1.x, t3 = b1.y - b3.y;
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
// Opening-detection line: only opening names like 'Hoshi' / 'Oku' use that opening's dedicated colour, other text stays default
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
    // 'Opening detection:' as its own paragraph, so bracketed info can be aligned to the start of the text after it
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
    // Bracketed content on its own line (aligned to the start of 'pre' / 'the')
    l2 = document.createElement('span');
    l2.className = 'rva-open-l2';
    l2.textContent = tail;
    div.appendChild(l2);
  } else {
    div.textContent = rvaOpeningText(en);
  }
  box.appendChild(div);
  // Precisely align by actual glyph width (works for full-width Chinese and proportional English alike)
  if (lead && l2) {
    try {
      var lw = lead.getBoundingClientRect().width;
      if (lw > 0) l2.style.paddingLeft = Math.round(lw) + 'px';
    } catch (eAl) {}
  }
  while (box.children.length > 200) box.removeChild(box.firstChild);
  box.scrollTop = box.scrollHeight;
}
// Explain the first 3 board variations once in the engine log (do not spam repeatedly)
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

/* ==================== Batch analysis ==================== */
var BATCH_KEY = 'gbcalc.rva.batch.v1';
var BATCH = {
  open: false, hist: false, items: [], sel: {}, anchor: '',
  running: false, pause: false, paused: false,
  cur: null, curHist: null,
  histItems: [], histSel: {}, histExportQueue: [], histFilter: 'all',
  exportQueue: null, _init: false, sessName: '', sessDate: '', _boardT: 0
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
// Auto-name a new game: current date/time; append (1) / (2) ... on duplicates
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
// Status badge on a history or batch entry: analysing / analysed / not analysed.
function batchStatusChip(it) {
  var st = (it && it.running) ? 'run' : ((it && it.analyzed) ? 'an' : 'un');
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
  var n = I18N[S.lang] || {};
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
    var arr = BATCH.items.slice(0, 500).map(function (it) {
      return { id: it.id, name: it.name, code: it.code, res: it.res || null,
               analyzed: !!it.analyzed, rule: batchRuleVal(it),
               created: it.created || Date.now(), date: it.date || '' };
    });
    localStorage.setItem(BATCH_KEY, JSON.stringify(arr));
  } catch (e) {}
}
function batchLoadPref() {
  try {
    var arr = JSON.parse(localStorage.getItem(BATCH_KEY) || '[]');
    if (!Array.isArray(arr)) return;
    arr.slice(0, 500).forEach(function (o) {
      if (!o || !o.code) return;
      var mv = [];
      try { mv = parseCode(o.code) || []; } catch (e) {}
      if (!mv.length) return;
      var rr = (o.rule === 0 || o.rule === 1 || o.rule === 2) ? o.rule
        : ((+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0);
      BATCH.items.push({ id: o.id || batchNewId(), name: batchLimitName(o.name || batchNowName()),
        code: o.code, _mv: mv, res: o.res || null, analyzed: !!o.analyzed, rule: rr,
        created: +o.created || Date.now(), date: o.date || '' });
    });
  } catch (e) {}
}
// CSV cell: quote it when it holds a comma, a quote or a newline, and double the inner quotes (RFC 4180).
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
  // First row: tabular position info (game name / opening / move count / rule / status)
  rows.push([
    en ? 'Name' : '局名', String(it.name || '').replace(/[\t\r\n]+/g, ' '),
    en ? 'Opening' : '开局', batchOpeningText(it),
    en ? 'Moves' : '手数', n,
    en ? 'Rule' : '规则', batchRuleText(it),
    en ? 'Status' : '状态', it.analyzed ? (en ? 'Analyzed' : '已分析') : (en ? 'Pending' : '未分析')
  ]);
  // Second row: per-move header, consistent with 'Analysis log.tsv'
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
function batchTsv(it) {
  return batchTable(it).map(function (r) { return batchSepLine(r, '\t'); }).join('\n') + '\n';
}
function batchCsv(it) {
  return batchTable(it).map(function (r) { return batchSepLine(r, ','); }).join('\n') + '\n';
}
// Parse a single CSV line (quoted fields and "" escapes supported).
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
  // Delimiter: a tab means TSV, otherwise a comma means CSV (covers the newly exported .csv files).
  var sep = raw.indexOf('\t') >= 0 ? '\t' : (raw.indexOf(',') >= 0 ? ',' : '\t');
  var lines = raw.split(/\r?\n/);
  var rows = lines.map(function (l) {
    return sep === ',' ? batchSplitCsvLine(l) : l.split('\t');
  });
  var meta = { name: '', status: '', code: '', res: null, rule: null };
  var headerAt = -1, cols = {};
  function tKey(x) { return String(x || '').trim().toLowerCase(); }
  for (var i = 0; i < rows.length; i++) {
    if (!rows[i].join('').trim()) continue;
    var p = rows[i];
    // Metadata rows (key/value pairs, compatible with legacy Name/Code/Result behaviour)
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
    // Legacy English header was Move / Coord / Winrate ... (first column is the move number)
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
    created: Date.now(), date: batchDate() };
}
function batchCodesFromTxt(text) {
  var out = [];
  String(text || '').replace(/^\uFEFF/, '').split(/\s+/).forEach(function (seg) {
    seg = batchSanitizeCode(seg, false);
    if (!seg) return;
    var mv = [];
    try { mv = parseCode(seg) || []; } catch (e) {}
    // File import: chunks with fewer than 5 moves are skipped; duplicate coordinates are already truncated by batchSanitizeCode.
    if (mv.length >= 5) out.push(seg);
  });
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
  else if (data && (data.code || data.position || data.moves)) arr = [data];
  var ruleNow = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  var out = [];
  arr.forEach(function (o, i) {
    if (typeof o === 'string') o = { code: o };
    if (!o || typeof o !== 'object') return;
    var code = String(o.code || o.position || '');
    if (!code && Array.isArray(o.moves)) {
      try {
        code = movesToCode(o.moves.map(function (m) {
          if (Array.isArray(m)) return { x: m[0], y: m[1], c: m[2] };
          return { x: +m.x, y: +m.y, c: +m.c };
        }));
      } catch (eMv) {}
    }
    if (!code) return;
    code = batchSanitizeCode(code, false);
    var mv = [];
    try { mv = parseCode(code) || []; } catch (eP) {}
    if (mv.length < 5) return;
    var rr = batchRuleVal(o.rule);
    if (rr == null) rr = ruleNow;
    var res = (o.res && typeof o.res === 'object') ? o.res : null;
    out.push({ name: batchLimitName(o.name || (arr.length > 1 ? fallbackName + '（' + (i + 1) + '）' : fallbackName)),
      code: code, _mv: mv, res: res, analyzed: !!o.analyzed || !!res, rule: rr,
      created: Date.now(), date: batchDate() });
  });
  return out;
}
function batchImportFiles(files) {
  var list = [].slice.call(files || []);
  if (!list.length) return;
  var tasks = list.map(function (f) {
    if (f.size > 50 * 1024) return Promise.resolve({ bad: true, items: [] });
    return f.text().then(function (txt) {
      var base = String(f.name || '').replace(/\.[^.]+$/, '') || batchNowName();
      var items = [];
      // JSON: a bare array, an object with items / games / records, or a single {code|position|moves} object.
      if (/\.json$/i.test(f.name) || /^\s*[\[{]/.test(txt.replace(/^\uFEFF/, ''))) {
        items = batchParseJson(txt, base);
      }
      // TSV and CSV share the same table parser, whether the fields are tab- or comma-separated.
      if (!items.length &&
          (/\.(tsv|csv)$/i.test(f.name) || txt.indexOf('\t') >= 0 || /^\s*[^,\n]+,[^,\n]+/.test(txt))) {
        var one = batchParseTsv(txt, base);
        if (one) {
          if (one.rule == null) one.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
          items.push(one);
        }
      }
      if (!items.length) {
        var codes = batchCodesFromTxt(txt);
        codes.forEach(function (code, i) {
          items.push({ name: batchLimitName(codes.length > 1 ? base + '（' + (i + 1) + '）' : base),
            code: code, _mv: parseCode(code), res: null, analyzed: false,
            rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0,
            created: Date.now(), date: batchDate() });
        });
      }
      return { bad: !items.length, items: items };
    }).catch(function () { return { bad: true, items: [] }; });
  });
  Promise.all(tasks).then(function (all) {
    var add = [], bad = 0;
    all.forEach(function (r) { if (r.bad) bad++; add = add.concat(r.items || []); });
    if (!add.length) { batchMsg('导入失败：格式有误'); return; }
    if (BATCH.items.length + add.length > 500) {
      batchMsg('局面代码数量过多，单次最多 500 个，不能导入');
      return;
    }
    add.forEach(function (it) { it.id = batchNewId(); it.name = batchUniqueName(it.name); BATCH.items.push(it); batchHistWrite(it); });
    BATCH.hist = false; batchSave(); batchRender(); batchStartBtn();
    batchMsg('已导入 ' + add.length + ' 个局面' + (bad ? '；' + bad + ' 个文件格式有误' : ''));
  });
}
function batchMsg(txt) {
  var m = rvaEl('bpMsg');
  if (m) m.textContent = txt || '';
}
function batchStartBtn() {
  var b = rvaEl('rvaBatchStart');
  if (!b) return;
  var can = BATCH.items.length > 0;
  b.style.display = BATCH.open ? '' : 'none';
  b.disabled = !can && !BATCH.running;
  b.classList.toggle('ready', can || BATCH.running);
  b.textContent = BATCH.running ? (BATCH.pause ? '继续分析' : '暂停分析')
    : (BATCH.paused ? '继续分析' : '开始分析');
}
function batchToggle(force) {
  BATCH.open = (force == null) ? !BATCH.open : !!force;
  var p = rvaEl('rvaBatchP'), b = rvaEl('rvaBatchBtn');
  if (p) p.style.display = BATCH.open ? 'flex' : 'none';
  if (b) b.textContent = BATCH.open ? rvaT('batchCancel') : rvaT('batch');
  if (!BATCH.open && BATCH.running) {
    BATCH.pause = true; BATCH.paused = true;
    try { RVA.stop = true; LocalAI.stopLane('main'); } catch (e) {}
  }
  if (!BATCH.open && BATCH.hist) batchHistShow(false);
  if (!BATCH.open) {
    try { batchCodeShow(false); } catch (eC) {}
    batchStartBtn();
    return;
  }
  // Reopening the pane falls back to "Start analysis"; "Resume analysis" appears only after the user clicks.
  BATCH.paused = false;
  batchRender(); batchStartBtn();
}

// ==================== Standalone panes: review analysis and history/batch analysis are draggable ====================
var __rvaIndepDrag = null;
function rvaIndepInitDrag() {
  ['rvaPane', 'rvaHistPane'].forEach(function (id) {
    var p = rvaEl(id);
    if (!p || p._rvaIndepDrag) return;
    p._rvaIndepDrag = true;
    var h = p.querySelector('.card-h');
    if (h) h.addEventListener('mousedown', function (e) { rvaIndepDown(e, p); });
  });
}
function rvaIndepDown(e, panel) {
  if (!RVA.indep || e.button !== 0) return;
  if (e.target && e.target.closest && e.target.closest('button,input,select,textarea,a')) return;
  var r = panel.getBoundingClientRect();
  if (!r.width) return;
  var ph = document.createElement('div');
  ph.className = 'rva-ph';
  ph.style.height = r.height + 'px';
  panel.parentNode.insertBefore(ph, panel);
  panel.classList.add('rva-floating');
  panel.style.position = 'fixed';
  panel.style.left = r.left + 'px';
  panel.style.top = r.top + 'px';
  panel.style.width = r.width + 'px';
  panel.style.height = r.height + 'px';
  panel.style.zIndex = 70;
  panel.style.pointerEvents = 'none';
  document.body.classList.add('rva-dragging');
  __rvaIndepDrag = { panel: panel, ph: ph, dx: e.clientX - r.left, dy: e.clientY - r.top, side: '' };
  document.addEventListener('mousemove', rvaIndepMove);
  document.addEventListener('mouseup', rvaIndepUp);
  e.preventDefault();
}
function rvaIndepSide(x) {
  var br = els.boardWrap.getBoundingClientRect();
  var narrow = (window.innerWidth || document.documentElement.clientWidth || 0) < 1180;
  if (narrow) {
    var rp = rvaEl('rvaPane');
    return (rp && rp.parentNode === els.dockR) ? 'R' : 'L';
  }
  return x < (br.left + br.right) / 2 ? 'L' : 'R';
}
function rvaIndepMove(e) {
  if (!__rvaIndepDrag) return;
  var d = __rvaIndepDrag;
  d.panel.style.left = (e.clientX - d.dx) + 'px';
  d.panel.style.top = (e.clientY - d.dy) + 'px';
  var side = rvaIndepSide(e.clientX);
  d.side = side;
  var dock = (side === 'R') ? els.dockR : els.dockL;
  if (!dock) return;
  if (!dock.classList.contains('has')) {
    dock.classList.add('has');
    dock.style.setProperty('--dock-w', '324px');
  }
  var kids = [].filter.call(dock.children, function (c) {
    return c.classList.contains('card') || c === d.ph;
  });
  var ref = null;
  for (var i = 0; i < kids.length; i++) {
    var rr = kids[i].getBoundingClientRect();
    if (e.clientY < (rr.top + rr.bottom) / 2) { ref = kids[i]; break; }
  }
  if (ref === d.ph) return;
  dock.insertBefore(d.ph, ref);
}
function rvaIndepUp() {
  if (!__rvaIndepDrag) return;
  var d = __rvaIndepDrag;
  __rvaIndepDrag = null;
  document.removeEventListener('mousemove', rvaIndepMove);
  document.removeEventListener('mouseup', rvaIndepUp);
  document.body.classList.remove('rva-dragging');
  d.panel.classList.remove('rva-floating');
  d.panel.style.position = ''; d.panel.style.left = ''; d.panel.style.top = '';
  d.panel.style.width = ''; d.panel.style.height = ''; d.panel.style.zIndex = '';
  d.panel.style.pointerEvents = '';
  var dock = d.ph.parentNode;
  if (dock) { dock.insertBefore(d.panel, d.ph); d.ph.parentNode.removeChild(d.ph); }
  RVA.indepAuto = false;
  rvaIndepSyncDocks();
  try { layoutBoard(); } catch (e1) {}
  rvaIndepLayout();
}
function rvaIndepSyncDocks() {
  [els.dockL, els.dockR].forEach(function (d) {
    if (!d) return;
    var has = !!d.querySelector('#rvaPane, #rvaHistPane');
    d.classList.toggle('has', has);
    if (has) d.style.setProperty('--dock-w', '324px');
  });
}
function rvaIndepLayout() {
  if (!RVA.indep) return;
  var hist = rvaEl('rvaHistPane'), rev = rvaEl('rvaPane');
  if (!hist) return;
  hist.style.height = '';
  var hd = hist.parentNode;
  if (!hd) return;
  if (rev && rev.parentNode === hd) {
    // Both panes on one side: the history pane keeps its taller default height and the column scrolls as a whole.
    hist.style.height = 'calc(100vh - 1.2rem)';
  } else {
    // Alone on one side: the pane follows the window height.
    hist.style.height = Math.max(320, hd.clientHeight) + 'px';
  }
}
// 2026-12-02 (user): when the window narrows, merge both panes onto one side automatically; widen it again and they return to one pane per side.
function rvaIndepAutoFit() {
  if (!RVA.indep) return;
  var rev = rvaEl('rvaPane'), hist = rvaEl('rvaHistPane');
  if (!rev || !hist) return;
  if (window.innerWidth < 1180) {
    if (hist.parentNode !== rev.parentNode) {
      var d = rev.parentNode;
      if (!d) return;
      d.appendChild(hist);
      RVA.indepAuto = true;
      rvaIndepSyncDocks();
      try { layoutBoard(); } catch (e0) {}
      rvaIndepLayout();
    }
  } else if (RVA.indepAuto) {
    var other = (rev.parentNode === els.dockL) ? els.dockR : els.dockL;
    if (other && hist.parentNode !== other) {
      other.appendChild(hist);
      RVA.indepAuto = false;
      rvaIndepSyncDocks();
      try { layoutBoard(); } catch (e1) {}
      rvaIndepLayout();
    }
  }
}
function rvaIndepBuild() {
  var rev = rvaEl('rvaPane'), bp = rvaEl('rvaBatchP');
  if (!rev || !bp || !els.dockL || !els.dockR || rvaEl('rvaHistPane')) return;
  var hist = document.createElement('section');
  hist.className = 'card rva-card';
  hist.id = 'rvaHistPane';
  hist.innerHTML =
    '<div class="card-h rva-hd">' +
      '<span class="ttl" id="rvaHistTitle">' + rvaT('histTitle') + '</span>' +
      '<span class="grow"></span>' +
      '<span id="rvaHistStartSlot"></span>' +
    '</div>' +
    '<div class="card-b rva-histbody" id="rvaHistBody"></div>';
  document.body.classList.add('rvaIndep');
  var start = rvaEl('rvaBatchStart');
  if (start) hist.querySelector('#rvaHistStartSlot').appendChild(start);
  hist.querySelector('#rvaHistBody').appendChild(bp);
  bp.style.display = 'flex';
  els.dockR.classList.add('has');
  els.dockR.style.setProperty('--dock-w', '324px');
  els.dockR.appendChild(hist);
  var ob = rvaEl('rvaBatchBtn');
  if (ob) ob.style.display = 'none';
  try { batchToggle(true); } catch (e0) {}
  try { batchStartBtn(); batchRender(); } catch (e1) {}
  rvaIndepInitDrag();
  rvaIndepLayout();
  try { layoutBoard(); } catch (e2) {}
}
function rvaIndepTeardown() {
  var hist = rvaEl('rvaHistPane'), rev = rvaEl('rvaPane'), bp = rvaEl('rvaBatchP');
  var start = rvaEl('rvaBatchStart'), box = rvaEl('rvaBatchBox');
  RVA.indepAuto = false;
  document.body.classList.remove('rvaIndep');
  if (BATCH.hist) { try { batchHistShow(false); } catch (eH) {} }
  try { batchToggle(false); } catch (eT) {}
  if (bp && rev) {
    var cb = rev.querySelector('.card-b'), log = rvaEl('rvaLogBox');
    if (cb) cb.insertBefore(bp, log || null);
  }
  if (start && box) { box.appendChild(start); start.style.display = 'none'; }
  if (hist && hist.parentNode) hist.parentNode.removeChild(hist);
  var ob = rvaEl('rvaBatchBtn');
  if (ob) ob.style.display = '';
  if (rev && els.dockL) {
    els.dockL.classList.add('has');
    els.dockL.style.setProperty('--dock-w', '324px');
    els.dockL.appendChild(rev);
  }
  rvaIndepSyncDocks();
  try { layoutBoard(); } catch (eL) {}
  try { rvaDrawChart(); } catch (eC) {}
}
function rvaIndepToggle() {
  RVA.indep = !RVA.indep;
  if (RVA.indep) rvaIndepBuild(); else rvaIndepTeardown();
  var b = rvaEl('bpIndep');
  if (b) b.textContent = RVA.indep ? rvaT('indepCancel') : rvaT('indep');
  if (RVA.indep) { try { rvaIndepAutoFit(); } catch (e0) {} }
  try { if (RVA.indep) rvaIndepLayout(); } catch (e1) {}
  try { layoutBoard(); } catch (e2) {}
  try { rvaDrawChart(); } catch (e3) {}
}
function batchRender() {
  var list = rvaEl('bpList');
  if (!list) return;
  var stick = list.scrollTop;
  if (BATCH.hist) { batchRenderHist(); return; }
  var html = '';
  BATCH.items.forEach(function (it) {
    var an = !!it.analyzed;
    var rr = batchRuleVal(it);
    var ruleTag = rr == null ? '' : '<span class="bp-rule ' + batchRuleClass(rr) + '">' +
      batchEsc(batchRuleName(rr)) + '</span>';
    html += '<div class="bp-item" data-id="' + batchEsc(it.id) + '">' +
      '<div class="bp-nm" title="双击重命名">' + batchEsc(it.name) + '</div>' +
      '<div class="bp-meta"><span>' + batchMoves(it).length + ' 手</span>' +
      batchStatusChip(it) +
      ruleTag + '<span class="grow"></span>' +
      (an ? '<button type="button" class="bp-exp" data-exp="1">导出</button>' : '') +
      '<span class="bp-date">' + batchEsc(it.date || '') + '</span></div></div>';
  });
  list.innerHTML = html || '<div class="bp-msg">还没有局面：用「文件」导入 txt/tsv/csv/json，或点「代码」输入。</div>';
  list.scrollTop = stick;
  batchPaintSel();
  batchStartBtn();
}
function batchHistDates() {
  var seen = {}, out = [];
  BATCH.histItems.forEach(function (it) {
    if (it.date && !seen[it.date]) { seen[it.date] = 1; out.push(it.date); }
  });
  out.sort(function (a, b) { return a < b ? 1 : (a > b ? -1 : 0); });
  return out;
}
function batchHistFilterText(f) {
  f = f || BATCH.histFilter || 'all';
  var en = S.lang === 'en';
  if (f === 'all') return en ? 'All' : '全部';
  if (f === 'month') return en ? 'Last month' : '近1个月';
  if (f === 'week') return en ? 'Last week' : '近一周';
  return f;
}
function batchHistFiltered() {
  var f = BATCH.histFilter || 'all', arr = BATCH.histItems.slice();
  if (f === 'month' || f === 'week') {
    var d = new Date();
    d.setHours(0, 0, 0, 0);
    if (f === 'week') d.setDate(d.getDate() - 6); else d.setDate(d.getDate() - 29);
    var lim = batchDate(d);
    arr = arr.filter(function (it) { return it.date >= lim; });
  } else if (/^\d{4}-\d{2}-\d{2}$/.test(f)) {
    if (batchHistDates().indexOf(f) < 0) { BATCH.histFilter = 'all'; return BATCH.histItems.slice(); }
    arr = arr.filter(function (it) { return it.date === f; });
  }
  arr.sort(function (a, b) { return a.date < b.date ? 1 : (a.date > b.date ? -1 : 0); });
  return arr;
}
function batchDatePopRender() {
  var pop = rvaEl('bpDatePop');
  if (!pop) return;
  var f = BATCH.histFilter || 'all', en = S.lang === 'en';
  function opt(v, t) {
    return '<button type="button" class="bp-dopt' + (f === v ? ' on' : '') +
      '" data-dv="' + batchEsc(v) + '">' + batchEsc(t) + '</button>';
  }
  var h = opt('all', en ? 'All' : '全部') + opt('month', en ? 'Last month' : '近1个月') +
    opt('week', en ? 'Last week' : '近一周') + '<div class="bp-dsplit"></div>';
  batchHistDates().forEach(function (d) { h += opt(d, d); });
  pop.innerHTML = h;
  var txt = rvaEl('bpDateTxt');
  if (txt) txt.textContent = batchHistFilterText(f);
}
function batchDateClose() {
  var p = rvaEl('bpDatePop');
  if (p) p.hidden = true;
}
function batchDatePick(v) {
  BATCH.histFilter = v || 'all';
  BATCH.histSel = {};
  batchDateClose();
  batchRenderHist();
}
function batchRenderHist() {
  var list = rvaEl('bpList');
  if (!list) return;
  var arr = batchHistFiltered();
  batchDatePopRender();
  var html = '', last = '';
  arr.forEach(function (it) {
    var id = it.date + '/' + it.name;
    if (it.date !== last) {
      html += '<div class="bp-datesep">' + batchEsc(it.date) + '</div>';
      last = it.date;
    }
    var rr = batchRuleVal(it);
    var ruleTag = rr == null ? '' : '<span class="bp-rule ' + batchRuleClass(rr) + '">' +
      batchEsc(batchRuleName(rr)) + '</span>';
    html += '<div class="bp-item" data-hid="' + batchEsc(id) + '" data-date="' + batchEsc(it.date) +
      '" data-name="' + batchEsc(it.name) + '">' +
      '<div class="bp-nm">' + batchEsc(it.name.replace(/\.tsv$/i, '')) + '</div>' +
      '<div class="bp-meta">' + ruleTag + '<span class="grow"></span>' +
      '<span class="bp-date">历史</span>' + batchStatusChip(it) + '</div></div>';
  });
  if (!html) {
    html = '<div class="bp-msg">' + (BATCH.histItems.length
      ? (S.lang === 'en' ? 'No games in the selected date range.' : '当前日期范围内没有局面。')
      : (S.lang === 'en' ? 'Analyze history is empty.' : 'Analyze history 文件夹还是空的。')) + '</div>';
  }
  list.innerHTML = html;
  batchPaintSel();
}
function batchPaintSel() {
  var list = rvaEl('bpList');
  if (!list) return;
  var map = BATCH.hist ? BATCH.histSel : BATCH.sel;
  [].forEach.call(list.querySelectorAll('.bp-item'), function (el) {
    var id = el.getAttribute('data-id') || el.getAttribute('data-hid');
    el.classList.toggle('sel', !!map[id]);
  });
}
function batchFind(id) {
  for (var i = 0; i < BATCH.items.length; i++) if (BATCH.items[i].id === id) return BATCH.items[i];
  return null;
}
function batchSelectOnly(id) {
  BATCH.sel = {}; if (id) BATCH.sel[id] = 1; BATCH.anchor = id || '';
  batchPaintSel();
}
function batchLoadBoard(it) {
  if (!it) return;
  BATCH.cur = it;
  BATCH.curHist = it._histFile ? { date: it._histDate || it.date, name: it._histFile } : null;
  // Each entry records its own evaluation rule; loading syncs the rule buttons to avoid miscomputing another rule's result under the current rule.
  var rr = batchRuleVal(it);
  if (rr == null) rr = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
  it.rule = rr;
  if (+S.rule !== rr) {
    S.rule = rr;
    try { rvaSaveRuleSetting(rr); } catch (eR) {}
  }
  try {
    if (RVA.run) { RVA.stop = true; try { LocalAI.stopLane('main'); } catch (e0) {} }
    if (RVA.anaOpen) { try { rvaToggleAna(); } catch (e1) {} }
    var mv = batchMoves(it).map(function (m) { return { x: m[0], y: m[1], c: m[2] }; });
    G.moves = mv; G.board = newBoard(); G.redo = [];
    // Switching games must clear the previous game's undo ring / navigation ring / review and endgame state, or it leaks into the new board.
    G.missRings = []; G.navMark = null; G.review = null; G.over = false;
    G.hover = null; G.lastStat = null;
    G.curve = []; G.heat = []; G.nums = []; G.coach = [];
    mv.forEach(function (m) { G.board[m.y][m.x] = m.c; });
    RVA.res = (it.analyzed && it.res) ? JSON.parse(JSON.stringify(it.res)) : {};
    RVA.pos = {}; RVA.run = false; RVA.stop = false; RVA.lastCompleted = !!it.analyzed;
    RVA.everRan = !!it.analyzed; RVA._openKey = '';
    RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = ''; RVA.hoverText = '';
    RVA.vA = 0; RVA.vB = 0; RVA.rangeN = 0; RVA.rangeUser = false;
    try { layoutBoard(); } catch (e2) {}
    try { paint(); } catch (e3) {}
    try { rvaSyncCode(); } catch (e4) {}
    try { rvaRangeEnsure(true); } catch (e5) {}
    try { rvaDrawChart(); } catch (e6) {}
    try { rvaSyncPane(); } catch (e7) {}
    try { rvaStatusRender(); } catch (e8) {}
  } catch (e) {}
}
function batchHistWrite(it) {
  if (!HOST || !it) return;
  it.date = it.date || batchDate();
  try { tellHost({ type: 'batchHistSave', name: it._histFile || batchFileBase(it), date: it.date, data: batchTsv(it) }); } catch (e) {}
}
// Whether the current board still matches the selected entry in the list
function batchCurMatches() {
  if (!BATCH.cur) return false;
  var code = '';
  try { code = movesToCode(G.moves) || ''; } catch (e) { return false; }
  return !!code && !!BATCH.cur.code && code === BATCH.cur.code;
}
function batchNameKey(s) { return String(s || '').replace(/\.tsv$/i, '').trim(); }
function batchSameGame(a, b) {
  if (!a || !b) return false;
  var ca = '', cb = '';
  try { ca = movesToCode(batchMoves(a)) || ''; cb = movesToCode(batchMoves(b)) || ''; } catch (e) {}
  return !!ca && ca === cb;
}
// Same position + same rule counts as the same evaluation; legacy entries with unknown rule do not overwrite across rules.
function batchSameEval(a, b) {
  if (!batchSameGame(a, b)) return false;
  var ra = batchRuleVal(a), rb = batchRuleVal(b);
  return ra != null && rb != null && ra === rb;
}
// After analysis completes, mark all batch / history entries with the same position and rule as analyzed
function batchMarkGameAnalyzed(src) {
  if (!src || !src.analyzed) return;
  var res = src.res ? JSON.parse(JSON.stringify(src.res)) : null;
  function apply(x) {
    if (!x || x === src || !batchSameEval(x, src)) return;
    x.analyzed = true;
    if (res) x.res = JSON.parse(JSON.stringify(res));
  }
  BATCH.items.forEach(apply);
  BATCH.histItems.forEach(apply);
}
// Reconcile batch list with history list state (when switching back to the default list, history's analyzed entries must override 'Not analyzed')
function batchReconcileLists() {
  var changed = false;
  // When a history entry has only a filename / date, fill in the rule marker from a same-named batch entry.
  BATCH.histItems.forEach(function (h) {
    if (h.rule != null) return;
    for (var i = 0; i < BATCH.items.length; i++) {
      var x = BATCH.items[i];
      if (x.rule == null) continue;
      if (batchNameKey(x.name) === batchNameKey(h.name) || batchSameGame(x, h)) {
        h.rule = x.rule; changed = true; break;
      }
    }
  });
  BATCH.items.forEach(function (it) {
    if (it.analyzed) return;
    for (var i = 0; i < BATCH.histItems.length; i++) {
      var h = BATCH.histItems[i];
      if (!h.analyzed) continue;
      var ri = batchRuleVal(it), rh = batchRuleVal(h);
      if (ri != null && rh != null) { if (ri !== rh) continue; }
      else if (batchNameKey(it.name) !== batchNameKey(h.name)) continue;
      if (batchSameGame(it, h) || batchNameKey(it.name) === batchNameKey(h.name)) {
        it.analyzed = true;
        if (it.rule == null && h.rule != null) it.rule = h.rule;
        if (h.res && !it.res) it.res = JSON.parse(JSON.stringify(h.res));
        changed = true; break;
      }
    }
  });
  BATCH.histItems.forEach(function (h) {
    if (h.analyzed) return;
    for (var i = 0; i < BATCH.items.length; i++) {
      var it = BATCH.items[i];
      if (!it.analyzed) continue;
      var ri = batchRuleVal(it), rh = batchRuleVal(h);
      if (ri != null && rh != null) { if (ri !== rh) continue; }
      else if (batchNameKey(it.name) !== batchNameKey(h.name)) continue;
      if (batchSameGame(it, h) || batchNameKey(it.name) === batchNameKey(h.name)) {
        h.analyzed = true;
        if (h.rule == null && it.rule != null) h.rule = it.rule;
        if (it.res && !h.res) h.res = JSON.parse(JSON.stringify(it.res));
        changed = true; break;
      }
    }
  });
  if (changed) batchSave();
}
// After 'Analyze' from the under-board / left dock completes, write results back to the batch or history entry
function batchSyncSelected() {
  if (!BATCH.cur) return false;
  if (!RVA.lastCompleted || !RVA.res || !Object.keys(RVA.res).length) return false;
  if (!batchCurMatches()) { BATCH.cur = null; BATCH.curHist = null; return false; }
  var it = BATCH.cur;
  it._mv = G.moves.map(function (m) { return [m.x, m.y, m.c]; });
  try { it.code = movesToCode(G.moves) || it.code; } catch (e0) {}
  it.res = JSON.parse(JSON.stringify(RVA.res));
  it.analyzed = true;
  it.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : (batchRuleVal(it) == null ? 0 : it.rule);
  if (BATCH.curHist) { it.date = BATCH.curHist.date; it._histFile = BATCH.curHist.name; }
  else it.date = it.date || batchDate();
  batchMarkGameAnalyzed(it);
  batchSave();
  batchHistWrite(it);
  var base = String(it._histFile || batchFileBase(it)).replace(/\.tsv$/i, '');
  for (var i = 0; i < BATCH.histItems.length; i++) {
    var h = BATCH.histItems[i];
    if (h.date === it.date && String(h.name || '').replace(/\.tsv$/i, '') === base) {
      h.analyzed = true;
      h.rule = it.rule;
      h.code = it.code;
      h._mv = it._mv;
      if (it.res) h.res = JSON.parse(JSON.stringify(it.res));
    }
  }
  if (BATCH.hist) batchRenderHist(); else batchRender();
  batchStartBtn();
  return true;
}
// Games played directly on the board also enter Analyze history (same game uses the same timestamp name, overwritten on update)
function batchBoardHistory(force) {
  if (!HOST || !G.moves || !G.moves.length) return;
  // The selected batch / history entry is written back by batchSyncSelected, avoiding a duplicate history record
  if (BATCH.cur && batchCurMatches()) return;
  var now = Date.now();
  if (!force && now - BATCH._boardT < 2500) return;
  BATCH._boardT = now;
  if (!BATCH.sessName) { BATCH.sessName = batchNowName(); BATCH.sessDate = batchDate(); }
  var code = '';
  try { code = movesToCode(G.moves) || ''; } catch (e) { return; }
  if (!code) return;
  var res = (RVA.lastCompleted && RVA.res && Object.keys(RVA.res).length)
    ? JSON.parse(JSON.stringify(RVA.res)) : null;
  var it = { name: BATCH.sessName, date: BATCH.sessDate, code: code,
    _mv: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
    res: res, analyzed: !!res,
    rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0 };
  try { tellHost({ type: 'batchHistSave', name: batchFileBase(it), date: it.date, data: batchTsv(it) }); } catch (e2) {}
}
function batchExportData(it) {
  return it.analyzed ? batchCsv(it)
    : batchSepLine([S.lang === 'en' ? 'Code' : '代码', batchCodeOf(it)], ',') + '\n';
}
function batchSaveCsv(name, data) {
  if (HOST) { try { tellHost({ type: 'saveTsv', name: name, data: data }); } catch (e) {} return; }
  try {
    var a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob(['\uFEFF' + data], { type: 'text/csv;charset=utf-8' }));
    a.download = name; a.click(); setTimeout(function () { URL.revokeObjectURL(a.href); }, 2000);
  } catch (e2) {}
}
function batchExportOne(it) {
  if (!it) return;
  batchSaveCsv(batchFileBase(it) + '.csv', batchExportData(it));
}
// Merge several entries into one CSV (the host only accepts a .tsv extension for its own writer, so CSV goes through the save-file dialog).
function batchExportMany(arr) {
  if (!arr || !arr.length) return;
  var data = arr.map(batchExportData).join('\r\n');
  var base = (S.lang === 'en' ? 'batch-export' : '全部导出') + '_' + batchNowName();
  batchSaveCsv(base + '.csv', data);
  batchMsg((S.lang === 'en' ? 'Exporting ' : '正在导出 ') + arr.length +
    (S.lang === 'en' ? ' games…' : ' 个已分析局面…'));
}
function batchExportSelected() {
  var arr = BATCH.items.filter(function (it) { return BATCH.sel[it.id]; });
  if (!arr.length) { batchMsg('请先选中要导出的条目'); return; }
  if (arr.length === 1) { batchExportOne(arr[0]); return; }
  batchExportMany(arr);
}
function batchDeleteSelected() {
  var ids = Object.keys(BATCH.sel).filter(function (id) { return BATCH.sel[id]; });
  if (!ids.length) { batchMsg('请先选中要删除的条目'); return; }
  ids.forEach(function (id) {
    var it = batchFind(id);
    if (!it) return;
    if (HOST) try { tellHost({ type: 'batchHistDelete', date: it.date || batchDate(), name: batchFileBase(it) + '.tsv' }); } catch (e) {}
  });
  BATCH.items = BATCH.items.filter(function (it) { return !BATCH.sel[it.id]; });
  BATCH.sel = {}; batchSave(); batchRender(); batchStartBtn();
  batchMsg('已删除 ' + ids.length + ' 个条目');
}
function batchCopySelected() {
  var arr = BATCH.items.filter(function (it) { return BATCH.sel[it.id]; });
  if (!arr.length) return;
  var txt = arr.map(function (it) { return batchExportData(it); }).join('\n');
  try { if (navigator.clipboard) navigator.clipboard.writeText(txt); } catch (e) {}
  if (HOST) try { tellHost({ type: 'copy', text: txt }); } catch (e2) {}
  batchMsg('已复制 ' + arr.length + ' 个条目');
}
function batchRenameInline(id) {
  var list = rvaEl('bpList');
  var el = list && list.querySelector('.bp-item[data-id="' + id + '"] .bp-nm');
  var it = batchFind(id);
  if (!el || !it) return;
  el.innerHTML = '<input class="bp-ren" type="text" maxlength="35">';
  var inp = el.firstChild;
  inp.value = it.name; inp.focus(); inp.select();
  var done = false;
  function commit(ok) {
    if (done) return; done = true;
    if (ok) {
      it.name = batchLimitName(inp.value);
      batchSave(); batchHistWrite(it); batchRender();
    } else batchRender();
  }
  inp.onblur = function () { commit(true); };
  inp.onkeydown = function (e) {
    if (e.key === 'Enter') { e.preventDefault(); commit(true); }
    else if (e.key === 'Escape') { e.preventDefault(); commit(false); }
  };
}
function batchContextMenu(ev, id) {
  var menu = rvaEl('bpMenu');
  if (!menu) return;
  if (!BATCH.sel[id]) batchSelectOnly(id);
  menu.innerHTML =
    '<button type="button" data-act="rename">重命名</button>' +
    '<button type="button" data-act="export">导出</button>' +
    '<button type="button" data-act="report">导出分析报告</button>' +
    '<button type="button" data-act="del">删除</button>' +
    '<button type="button" data-act="copy">复制 (Ctrl+C)</button>';
  menu.style.left = Math.min(ev.clientX, window.innerWidth - 180) + 'px';
  menu.style.top = Math.min(ev.clientY, window.innerHeight - 180) + 'px';
  menu.classList.add('on');
  menu.onclick = function (e) {
    var b = e.target.closest('button[data-act]');
    if (!b) return;
    var act = b.getAttribute('data-act');
    menu.classList.remove('on');
    if (act === 'rename') batchRenameInline(id);
    else if (act === 'export') batchExportSelected();
    else if (act === 'del') batchDeleteSelected();
    else if (act === 'copy') batchCopySelected();
    else if (act === 'report') {
      var it = batchFind(id);
      if (it) { batchLoadBoard(it); setTimeout(function () { try { rvaExportAnalysis(); } catch (e) {} }, 60); }
    }
  };
}
function batchHistShow(on) {
  BATCH.hist = !!on;
  var ttl = rvaEl('bpTtl'), acts = rvaEl('bpActs'), norm = rvaEl('bpNormActs'),
      histB = rvaEl('bpHistBtn'), foot = rvaEl('bpFoot'), dateBar = rvaEl('bpDateBar');
  if (ttl) ttl.textContent = on ? '历史' : '导入';
  if (acts) acts.hidden = !on;
  if (norm) norm.hidden = on;
  if (histB) histB.textContent = on ? '返回' : '历史';
  if (foot) foot.hidden = on;
  if (dateBar) dateBar.hidden = !on;
  batchDateClose();
  if (on) {
    try { batchCodeShow(false); } catch (eC) {}
    try { batchBoardHistory(true); } catch (eBH) {}
    if (HOST) setTimeout(function () { try { tellHost({ type: 'batchHistList' }); } catch (e) {} }, 280);
    batchReconcileLists();
    batchRenderHist();
  } else {
    BATCH.histFilter = 'all';
    batchReconcileLists();
    batchRender();
  }
}
function batchSelectAll() {
  if (BATCH.hist) {
    BATCH.histSel = {};
    batchHistFiltered().forEach(function (it) { BATCH.histSel[it.date + '/' + it.name] = 1; });
  } else {
    BATCH.sel = {};
    BATCH.items.forEach(function (it) { BATCH.sel[it.id] = 1; });
  }
  batchPaintSel();
}
function batchClear() {
  if (!BATCH.items.length) return;
  BATCH.items = []; BATCH.sel = {}; batchSave(); batchRender(); batchStartBtn();
  batchMsg('已清除列表');
}
function batchSleep(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function batchSelectFirstUnanalyzed() {
  for (var i = 0; i < BATCH.items.length; i++) if (!BATCH.items[i].analyzed) return BATCH.items[i];
  return null;
}
async function batchRun() {
  if (BATCH.running) return;
  if (!BATCH.items.length) { batchMsg('列表为空'); return; }
  BATCH.running = true; BATCH.pause = false; BATCH.paused = false;
  BATCH.items.forEach(function (x) { x.running = false; });
  batchStartBtn(); batchRender();
  while (!BATCH.pause) {
    var it = batchSelectFirstUnanalyzed();
    if (!it) break;
    it.running = true;
    batchSelectOnly(it.id);
    batchLoadBoard(it);
    batchRender();
    batchMsg('正在分析：' + it.name);
    try {
      if (RVA.run) { RVA.stop = true; try { LocalAI.stopLane('main'); } catch (e0) {} }
      if (RVA.anaOpen) { try { rvaToggleAna(); } catch (e1) {} }
      await rvaAnalyzeAll(true);
      for (var w = 0; w < 600 && RVA.run; w++) await batchSleep(100);
      if (RVA.lastCompleted && RVA.res && Object.keys(RVA.res).length) {
        it.res = JSON.parse(JSON.stringify(RVA.res));
        it.analyzed = true;
        it.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : it.rule;
        it.date = it.date || batchDate();
        batchMarkGameAnalyzed(it);
        batchSave(); batchHistWrite(it);
      }
    } catch (e2) {}
    it.running = false;
    batchRender();
  }
  BATCH.items.forEach(function (x) { x.running = false; });
  BATCH.running = false; batchStartBtn(); batchRender();
  batchMsg(BATCH.pause ? '已暂停，可继续分析' : '批量分析完成');
}
function batchToggleRun() {
  if (BATCH.running) {
    BATCH.pause = true; BATCH.paused = true;
    try { RVA.stop = true; LocalAI.stopLane('main'); } catch (e) {}
    batchStartBtn(); batchMsg('正在暂停…'); return;
  }
  BATCH.paused = false;
  batchRun();
}
function batchHistLoad(date, name) {
  if (HOST) { try { tellHost({ type: 'batchHistRead', date: date, name: name }); } catch (e) {} }
  batchMsg('正在读取历史：' + name);
}
function batchHistDeleteSel() {
  var ids = Object.keys(BATCH.histSel).filter(function (k) { return BATCH.histSel[k]; });
  if (!ids.length) return;
  ids.forEach(function (id) {
    var it = BATCH.histItems.filter(function (x) { return x.date + '/' + x.name === id; })[0];
    if (!it || !HOST) return;
    try { tellHost({ type: 'batchHistDelete', date: it.date, name: it.name }); } catch (e) {}
  });
  batchMsg('已请求删除 ' + ids.length + ' 个历史文件');
}
function batchHistExportSel() {
  var ids = Object.keys(BATCH.histSel).filter(function (k) { return BATCH.histSel[k]; });
  if (!ids.length) { batchMsg('请先选择历史条目'); return; }
  BATCH.histExportQueue = ids.map(function (id) {
    var it = BATCH.histItems.filter(function (x) { return x.date + '/' + x.name === id; })[0];
    return it ? { date: it.date, name: it.name } : null;
  }).filter(Boolean);
  var q = BATCH.histExportQueue;
  if (q.length) batchHistLoad(q[0].date, q[0].name);
}
function batchOnHost(d) {
  if (!d || !d.type) return;
  if (d.type === 'batchHistList') {
    BATCH.histItems = Array.isArray(d.items) ? d.items : [];
    // When a history list has no rule field, first try to recognise it from suffixes in the filename such as '(Renju)'.
    BATCH.histItems.forEach(function (h) {
      if (h.rule == null) h.rule = batchRuleFromText(h.name || '');
    });
    batchReconcileLists();
    if (BATCH.hist) batchRenderHist();
  } else if (d.type === 'batchHistText') {
    var it = batchParseTsv(d.text, String(d.name || '').replace(/\.tsv$/i, ''));
    if (BATCH.histExportQueue && BATCH.histExportQueue.length &&
        BATCH.histExportQueue[0].date === d.date && BATCH.histExportQueue[0].name === d.name) {
      var q = BATCH.histExportQueue.shift();
      if (it) batchExportOne(it);
      if (BATCH.histExportQueue.length) {
        var nx = BATCH.histExportQueue[0];
        batchHistLoad(nx.date, nx.name);
      }
      return;
    }
    if (it) {
      it.id = 'h:' + d.date + ':' + d.name;
      it.name = String(d.name || '').replace(/\.tsv$/i, '') || it.name;
      it.date = d.date;
      it._histFile = d.name;
      it._histDate = d.date;
      if (it.rule == null) it.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0;
      var hi = null;
      for (var z = 0; z < BATCH.histItems.length; z++) {
        var hz = BATCH.histItems[z];
        if (hz.date === d.date && hz.name === d.name) { hi = hz; break; }
      }
      if (hi) {
        hi.analyzed = it.analyzed;
        hi.rule = it.rule;
        hi.code = it.code;
        hi._mv = it._mv;
        hi.res = it.res ? JSON.parse(JSON.stringify(it.res)) : null;
      }
      batchReconcileLists();
      batchLoadBoard(it);
      if (BATCH.hist) batchRenderHist();
      batchMsg('已载入历史：' + d.name);
    } else batchMsg('历史文件格式有误：' + d.name);
  } else if (d.type === 'batchHistDeleted') {
    if (d.ok) {
      BATCH.histItems = BATCH.histItems.filter(function (x) { return !(x.date === d.date && x.name === d.name); });
      delete BATCH.histSel[d.date + '/' + d.name];
      if (BATCH.hist) batchRenderHist();
      batchMsg('已删除历史文件');
    }
  } else if (d.type === 'batchFolderPicked') {
    if (!d.path || !BATCH.exportQueue) { BATCH.exportQueue = null; return; }
    var q2 = BATCH.exportQueue; BATCH.exportQueue = null;
    q2.forEach(function (it) {
      try { tellHost({ type: 'batchWriteToFolder', path: d.path, name: batchFileBase(it) + '.csv', data: batchExportData(it) }); } catch (e) {}
    });
    batchMsg('正在导出 ' + q2.length + ' 个已分析局面…');
  } else if (d.type === 'batchFileSaved') {
    if (d.ok) batchMsg('已导出：' + (d.name || ''));
  } else if (d.type === 'batchHistSaved') {
    if (!d.ok) batchMsg('历史保存失败：' + (d.name || ''));
  } else if (d.type === 'batchClip') {
    if (BATCH.open) batchInsertCodeText(d.text || '');
  } else if (d.type === 'tsvSaved') {
    if (d.ok) batchMsg('CSV 已保存');
  }
}
function batchCodeShow(on) {
  var w = rvaEl('bpCodeWrap');
  if (!w) return;
  w.classList.toggle('on', !!on);
  var b = rvaEl('bpCodeBtn');
  if (b) b.textContent = on ? '关闭代码' : '代码';
  var l = rvaEl('bpCodeLoad');
  if (l) l.style.display = on ? '' : 'none';
  if (on) {
    var c = rvaEl('bpCodeIn');
    if (c) {
      var blk = c.lastElementChild;
      if (!blk) { blk = batchNewBlock(''); c.appendChild(blk); }
      blk.focus();
    }
  }
}
function batchReadClipboard() {
  // navigator.clipboard.readText() throws NotAllowedError when the WebView loses focus;
  // the desktop edition reads the system clipboard through the host instead, so Ctrl+V always works.
  if (HOST) {
    try { tellHost({ type: 'batchClipRead' }); return; } catch (e0) {}
  }
  if (navigator.clipboard && navigator.clipboard.readText) {
    navigator.clipboard.readText().then(function (t) {
      batchInsertCodeText(t);
    }).catch(function () { batchMsg('无法读取剪贴板，请重试'); });
  } else batchMsg('当前环境不支持剪贴板读取');
}
function batchCodeNewAfter(cb) {
  var codeIn = rvaEl('bpCodeIn');
  if (!codeIn) return null;
  var nb = batchNewBlock('');
  if (cb && cb.nextSibling) codeIn.insertBefore(nb, cb.nextSibling);
  else codeIn.appendChild(nb);
  try { nb.focus(); } catch (e) {}
  return nb;
}
function batchSanitizeCode(raw, keepPartial) {
  // Keep only coordinate characters a-o / 0-9; on a repeated coordinate truncate from the repetition, keeping the earlier unique prefix.
  // Do not strip invalid characters before parsing: that would turn h8x7 into h87; invalid characters must act as coordinate boundaries.
  var s = String(raw == null ? '' : raw).toLowerCase();
  var out = '', seen = {}, i = 0;
  while (i < s.length) {
    var ch = s.charAt(i);
    if (ch < 'a' || ch > 'o') { i++; continue; }
    var j = i + 1, digits = '';
    while (j < s.length) {
      var d = s.charAt(j);
      if (d < '0' || d > '9') break;
      digits += d; j++;
    }
    if (!digits) {
      // A half-typed coordinate (letter only) is kept while the user continues typing digits
      if (keepPartial && j === s.length) out += ch;
      i = j; continue;
    }
    var val = parseInt(digits, 10);
    var valid = digits.length <= 2 && digits.charAt(0) !== '0' && val >= 1 && val <= 15;
    if (!valid) { i = j; continue; }
    var key = (ch.charCodeAt(0) - 97) + ',' + (15 - val);
    if (seen[key]) break;
    seen[key] = 1;
    out += ch + String(val);
    i = j;
  }
  return out;
}
function batchInsertCodeText(txt) {
  var codeIn = rvaEl('bpCodeIn');
  if (!codeIn) return;
  var parts = String(txt || '').split(/\s+/).filter(Boolean);
  parts = parts.map(function (p) { return batchSanitizeCode(p, false); }).filter(Boolean);
  if (!parts.length) { batchMsg('局面代码无效'); return; }
  var cb = null;
  try {
    cb = (document.activeElement && document.activeElement.closest)
      ? document.activeElement.closest('.bp-cb') : null;
  } catch (e0) {}
  if (!cb) cb = codeIn.lastElementChild;
  if (!cb) { cb = batchNewBlock(''); codeIn.appendChild(cb); }
  cb.textContent = parts.shift() || '';
  var ref = cb;
  parts.forEach(function (p2) {
    var nb = batchNewBlock(p2);
    if (ref.nextSibling) codeIn.insertBefore(nb, ref.nextSibling); else codeIn.appendChild(nb);
    ref = nb;
  });
  // After pasting, automatically open the next empty chunk (previous chunk gets a sky-blue dashed outline), cursor left in the empty chunk
  batchCodeNewAfter(ref);
  batchMsg('已按空格/换行分成 ' + (parts.length + 1) + ' 块，按「加载」加入列表');
}
function rvaBatchInit() {
  var p = rvaEl('rvaBatchP');
  if (!p || BATCH._init) return;
  BATCH._init = true;
  p.innerHTML =
    '<div class="bp-top">' +
      '<div class="bp-src">' +
        '<div class="bp-src-h"><span class="bp-ttl" id="bpTtl">导入</span>' +
          '<span class="bp-src-btns" id="bpNormActs">' +
            '<button type="button" class="bp-btn bp-blue" id="bpFileBtn">文件</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpCodeBtn">代码</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpCodeLoad" style="display:none">加载</button>' +
          '</span>' +
          '<span class="bp-src-btns" id="bpActs" hidden>' +
            '<button type="button" class="bp-btn bp-blue" id="bpSelAllH">全选</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpExpH">导出</button>' +
            '<button type="button" class="bp-btn bp-blue" id="bpDelH">删除</button>' +
          '</span>' +
          '<div class="bp-datebar" id="bpDateBar" hidden>' +
            '<div class="bp-datewrap" id="bpDateWrap">' +
              '<button type="button" class="bp-datebtn" id="bpDateBtn">' +
                '<span id="bpDateTxt">全部</span><span class="bp-caret">▾</span></button>' +
              '<div class="bp-datepop" id="bpDatePop" hidden></div>' +
            '</div>' +
          '</div>' +
        '</div>' +
      '</div>' +
      '<button type="button" class="bp-hist bp-btn bp-blue" id="bpHistBtn">历史</button>' +
    '</div>' +
    '<div class="bp-code" id="bpCodeWrap"><div class="bp-code-in" id="bpCodeIn" contenteditable="true" spellcheck="false"></div></div>' +
    '<div class="bp-list" id="bpList" tabindex="0"></div>' +
    '<div class="bp-msg" id="bpMsg"></div>' +
    '<div class="bp-foot" id="bpFoot">' +
      '<button type="button" class="bp-btn bp-blue" id="bpExpAll">全部导出</button><span class="grow"></span>' +
      '<button type="button" class="bp-btn bp-blue" id="bpIndep">独立板块</button><span class="grow"></span>' +
      '<button type="button" class="bp-btn bp-blue" id="bpSelAll">全选</button>' +
      '<button type="button" class="bp-btn bp-blue" id="bpClear">清除</button></div>' +
    '<input type="file" id="bpFileInput" multiple accept=".txt,.tsv,.csv,.json,text/plain,text/csv,application/json" style="display:none">' +
    '<div class="bp-menu" id="bpMenu"></div>';
  var codeIn = rvaEl('bpCodeIn');
  if (codeIn) {
    codeIn.appendChild(batchNewBlock(''));
    codeIn.addEventListener('keydown', function (e) {
      // While entering codes, isolate global board shortcuts (space still handled locally for chunking) to avoid triggering analysis / navigation / deletion.
      if (e.key !== 'Escape') e.stopPropagation();
      var cb = e.target.closest ? e.target.closest('.bp-cb') : null;
      if ((e.ctrlKey || e.metaKey) && (e.key === 'v' || e.key === 'V')) {
        e.preventDefault();
        batchReadClipboard();
        return;
      }
      if (!cb) return;
      if (e.key === 'Enter' && !e.ctrlKey) {
        e.preventDefault();
        var c1 = batchSanitizeCode(cb.textContent, false);
        cb.textContent = c1;
        if (!c1) return;
        batchCodeNewAfter(cb);
      } else if ((e.key === 'Enter' && e.ctrlKey) || e.key === ' ') {
        e.preventDefault();
        var c2 = batchSanitizeCode(cb.textContent, false);
        cb.textContent = c2;
        if (!c2) return;
        batchCodeNewAfter(cb);
      } else if (e.key === 'Backspace' && !cb.textContent) {
        var prev = cb.previousElementSibling;
        if (prev) { e.preventDefault(); cb.remove(); prev.focus(); }
      }
    });
    codeIn.addEventListener('paste', function (e) {
      e.stopPropagation();
      var txt = '';
      try { txt = (e.clipboardData || window.clipboardData).getData('text'); } catch (eP) {}
      e.preventDefault();
      if (!txt) return;
      batchInsertCodeText(txt);
    });
    // Fallback: when the browser's native paste has already put text into a chunk (possibly with spaces/newlines), split into chunks automatically
    codeIn.addEventListener('input', function (e) {
      var cb = e.target && e.target.closest ? e.target.closest('.bp-cb') : null;
      if (!cb) return;
      var raw = cb.innerText || cb.textContent || '';
      if (/\s/.test(raw)) { batchInsertCodeText(raw); return; }
      var clean = batchSanitizeCode(raw, true);
      if (clean !== raw) {
        cb.textContent = clean;
        try {
          var rg = document.createRange();
          rg.selectNodeContents(cb);
          rg.collapse(false);
          var sel = window.getSelection();
          sel.removeAllRanges(); sel.addRange(rg);
        } catch (eCaret) {}
      }
    });
  }
  var list = rvaEl('bpList');
  if (list) {
    list.addEventListener('click', function (e) {
      var el = e.target.closest('.bp-item');
      if (!el) return;
      if (e.target.closest('.bp-exp')) {
        var it0 = batchFind(el.getAttribute('data-id'));
        if (it0) batchExportOne(it0);
        return;
      }
      if (BATCH.hist) {
        var id = el.getAttribute('data-hid');
        if (e.ctrlKey || e.metaKey) BATCH.histSel[id] = !BATCH.histSel[id];
        else if (e.shiftKey && BATCH.anchor) {
          var a = batchHistIndex(BATCH.anchor), b = batchHistIndex(id);
          if (a >= 0 && b >= 0) {
            BATCH.histSel = {};
            for (var i = Math.min(a, b); i <= Math.max(a, b); i++) {
              var hi = BATCH.histItems[i]; BATCH.histSel[hi.date + '/' + hi.name] = 1;
            }
          }
        } else { BATCH.histSel = {}; BATCH.histSel[id] = 1; }
        BATCH.anchor = id; batchPaintSel();
        batchHistLoad(el.getAttribute('data-date'), el.getAttribute('data-name'));
        return;
      }
      var id2 = el.getAttribute('data-id');
      if (e.shiftKey && BATCH.anchor) {
        var ia = batchIndex(BATCH.anchor), ib = batchIndex(id2);
        if (ia >= 0 && ib >= 0) {
          BATCH.sel = {};
          for (var j = Math.min(ia, ib); j <= Math.max(ia, ib); j++) BATCH.sel[BATCH.items[j].id] = 1;
        }
      } else if (e.ctrlKey || e.metaKey) {
        BATCH.sel[id2] = !BATCH.sel[id2]; BATCH.anchor = id2;
      } else {
        BATCH.sel = {}; BATCH.sel[id2] = 1; BATCH.anchor = id2;
      }
      batchPaintSel();
      var it = batchFind(id2);
      if (it) batchLoadBoard(it);
    });
    list.addEventListener('dblclick', function (e) {
      if (BATCH.hist) return;
      var nm = e.target.closest('.bp-nm');
      var el = e.target.closest('.bp-item');
      if (nm && el) { e.preventDefault(); batchRenameInline(el.getAttribute('data-id')); }
    });
    list.addEventListener('contextmenu', function (e) {
      if (BATCH.hist) return;
      var el = e.target.closest('.bp-item');
      if (!el) return;
      e.preventDefault();
      batchContextMenu(e, el.getAttribute('data-id'));
    });
    list.addEventListener('dragover', function (e) { e.preventDefault(); list.classList.add('drop'); });
    list.addEventListener('dragleave', function () { list.classList.remove('drop'); });
    list.addEventListener('drop', function (e) {
      e.preventDefault(); list.classList.remove('drop');
      if (e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files.length)
        batchImportFiles(e.dataTransfer.files);
    });
    list.addEventListener('paste', function (e) {
      if (e.clipboardData && e.clipboardData.files && e.clipboardData.files.length) {
        e.preventDefault(); batchImportFiles(e.clipboardData.files); return;
      }
      var t = (e.clipboardData || window.clipboardData).getData('text');
      if (t) { e.preventDefault(); batchAddCode(t); }
    });
    list.addEventListener('mousedown', function (e) {
      if (e.button !== 0 || BATCH.hist) return;
      if (e.target.closest('.bp-item') || e.target.closest('button')) return;
      var r = list.getBoundingClientRect(), sx = e.clientX, sy = e.clientY, box = null, moved = false;
      var baseSel = e.ctrlKey ? JSON.parse(JSON.stringify(BATCH.sel)) : {};
      function move(ev) {
        if (!moved && Math.abs(ev.clientX - sx) + Math.abs(ev.clientY - sy) < 5) return;
        moved = true;
        if (!box) { box = document.createElement('div'); box.className = 'bp-dragbox'; list.appendChild(box); }
        var x0 = Math.min(sx, ev.clientX) - r.left + list.scrollLeft,
            y0 = Math.min(sy, ev.clientY) - r.top + list.scrollTop,
            x1 = Math.max(sx, ev.clientX) - r.left + list.scrollLeft,
            y1 = Math.max(sy, ev.clientY) - r.top + list.scrollTop;
        box.style.left = x0 + 'px'; box.style.top = y0 + 'px';
        box.style.width = Math.max(1, x1 - x0) + 'px'; box.style.height = Math.max(1, y1 - y0) + 'px';
        BATCH.sel = JSON.parse(JSON.stringify(baseSel));
        [].forEach.call(list.querySelectorAll('.bp-item'), function (itEl) {
          var rr = itEl.getBoundingClientRect();
          var ix0 = rr.left - r.left + list.scrollLeft, iy0 = rr.top - r.top + list.scrollTop;
          if (ix0 < x1 && ix0 + rr.width > x0 && iy0 < y1 && iy0 + rr.height > y0)
            BATCH.sel[itEl.getAttribute('data-id')] = 1;
        });
        batchPaintSel();
      }
      function up() {
        document.removeEventListener('mousemove', move);
        if (box) box.remove();
        if (!moved) {
          if (!e.ctrlKey) { BATCH.sel = {}; batchPaintSel(); }
        }
        list.focus();
      }
      document.addEventListener('mousemove', move);
      document.addEventListener('mouseup', up, { once: true });
    });
  }
  var onId = function (id, fn) { var b = rvaEl(id); if (b) b.onclick = fn; };
  onId('bpFileBtn', function () { var f = rvaEl('bpFileInput'); if (f) f.click(); });
  onId('bpCodeBtn', function () {
    var w = rvaEl('bpCodeWrap');
    batchCodeShow(!(w && w.classList.contains('on')));
  });
  onId('bpCodeLoad', batchCodeAddAll);
  onId('bpHistBtn', function () { batchHistShow(!BATCH.hist); });
  onId('bpDateBtn', function (e) {
    if (e) { e.preventDefault(); e.stopPropagation(); }
    var p = rvaEl('bpDatePop');
    if (!p) return;
    if (p.hidden) { batchDatePopRender(); p.hidden = false; } else p.hidden = true;
  });
  var dp = rvaEl('bpDatePop');
  if (dp) dp.onclick = function (e) {
    var b = e.target && e.target.closest ? e.target.closest('.bp-dopt') : null;
    if (b) batchDatePick(b.getAttribute('data-dv'));
  };
  document.addEventListener('click', function (e) {
    var w = rvaEl('bpDateWrap');
    if (w && e.target && !w.contains(e.target)) batchDateClose();
  });
  document.addEventListener('keydown', function (e) { if (e.key === 'Escape') batchDateClose(); });
  onId('bpSelAllH', batchSelectAll);
  onId('bpExpH', batchHistExportSel);
  onId('bpDelH', batchHistDeleteSel);
  onId('bpSelAll', batchSelectAll);
  onId('bpExpAll', function () {
    var arr = BATCH.items.filter(function (it) { return it.analyzed; });
    if (!arr.length) { batchMsg('没有已分析的条目'); return; }
    batchExportMany(arr);
  });
  onId('bpClear', batchClear);
  onId('bpIndep', function () { rvaIndepToggle(); });
  var fi = rvaEl('bpFileInput');
  if (fi) fi.onchange = function () { batchImportFiles(fi.files); fi.value = ''; };
  var startB = rvaEl('rvaBatchStart');
  if (startB) startB.onclick = batchToggleRun;
  var openB = rvaEl('rvaBatchBtn');
  if (openB) openB.onclick = function () { batchToggle(); };
  document.addEventListener('click', function (e) {
    var m = rvaEl('bpMenu');
    if (m && m.classList.contains('on') && !m.contains(e.target)) m.classList.remove('on');
  });
  document.addEventListener('keydown', function (e) {
    if (!BATCH.open) return;
    var t = e.target, tag = (t && t.tagName || '').toLowerCase();
    if (tag === 'input' || tag === 'textarea' || (t && t.isContentEditable)) return;
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'a') { e.preventDefault(); batchSelectAll(); }
    else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'c') { e.preventDefault(); batchCopySelected(); }
    else if (e.key === 'Delete') { e.preventDefault(); if (BATCH.hist) batchHistDeleteSel(); else batchDeleteSelected(); }
  });
  try {
    window.chrome.webview.addEventListener('message', function (ev) {
      var d = ev.data;
      if (typeof d === 'string') { try { d = JSON.parse(d); } catch (e) { return; } }
      batchOnHost(d);
    });
  } catch (e) {}
  batchLoadPref();
  batchRender();
  batchStartBtn();
  var ib0 = rvaEl('bpIndep');
  if (ib0) ib0.textContent = RVA.indep ? rvaT('indepCancel') : rvaT('indep');
  var bb0 = rvaEl('rvaBatchBtn');
  if (bb0) bb0.textContent = BATCH.open ? rvaT('batchCancel') : rvaT('batch');
}
function batchIndex(id) {
  for (var i = 0; i < BATCH.items.length; i++) if (BATCH.items[i].id === id) return i;
  return -1;
}
function batchHistIndex(id) {
  for (var i = 0; i < BATCH.histItems.length; i++)
    if (BATCH.histItems[i].date + '/' + BATCH.histItems[i].name === id) return i;
  return -1;
}
function batchAddCode(text) {
  var codes = String(text || '').split(/\s+/).filter(Boolean);
  var add = [];
  codes.forEach(function (c) {
    c = batchSanitizeCode(c, false);
    if (!c) return;
    var mv = [];
    try { mv = parseCode(c) || []; } catch (e) {}
    if (mv.length) add.push({ id: batchNewId(), name: batchLimitName(batchNowName()),
      code: c, _mv: mv, res: null, analyzed: false,
      rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0,
      created: Date.now(), date: batchDate() });
  });
  if (!add.length) { batchMsg('局面代码无效'); return; }
  if (BATCH.items.length + add.length > 500) { batchMsg('局面代码数量过多（最多 500 个）'); return; }
  add.forEach(function (it) { it.name = batchUniqueName(it.name); BATCH.items.push(it); batchHistWrite(it); });
  BATCH.hist = false; batchSave(); batchRender(); batchStartBtn();
  batchMsg('已加入 ' + add.length + ' 个局面');
}
function batchCodeAddAll() {
  var codeIn = rvaEl('bpCodeIn');
  if (!codeIn) return;
  var txt = [];
  [].forEach.call(codeIn.querySelectorAll('.bp-cb'), function (b) {
    var c = batchSanitizeCode(b.textContent, false);
    if (c) txt.push(c);
  });
  if (!txt.length) { batchMsg('局面代码无效'); return; }
  batchAddCode(txt.join(' '));
  codeIn.innerHTML = '';
  var nb = batchNewBlock('');
  codeIn.appendChild(nb);
  try { nb.focus(); } catch (e) {}
}

// Trend chart for export (a separate high-resolution white-background canvas, bars / curve follow the user's current choice)
function rvaExportChartPng(en) {
  var W = 1600, H = 620;
  var cv = document.createElement('canvas');
  cv.width = W; cv.height = H;
  var ctx = cv.getContext('2d');
  ctx.fillStyle = '#ffffff'; ctx.fillRect(0, 0, W, H);
  var n = G.moves.length;
  var evalMode = (RVA.show === 'eval');
  var isBar = (RVA.chart === 'bar');
  var mode = RVA.mode;
  var BLACK = '#7a5af8', WHITE = '#4fb8ef';
  var INK = '#2a2f37', MUTED = '#6b7280', GRID = '#e4e8ef';
  var padL = 84, padR = 36, padT = 112, padB = 82;
  var x0 = padL, x1 = W - padR, y0 = padT, y1 = H - padB;
  var pw = x1 - x0, ph = y1 - y0;

  var vals = [];
  var maxAbs = 0;
  for (var i = 1; i <= n; i++) {
    var d = RVA.res[i] || null;
    var wr = (d && typeof d.wr === 'number' && isFinite(d.wr)) ? Math.max(0, Math.min(1, d.wr)) : null;
    var ev = (d && typeof d.ev === 'number' && isFinite(d.ev)) ? d.ev : null;
    vals.push({ i: i, m: G.moves[i - 1], wr: wr, ev: ev,
                prob: !!(d && (d.lossWr != null ? d.lossWr >= 0.12 : d.quality === 'bad')) });
    if (ev != null) maxAbs = Math.max(maxAbs, Math.abs(ev));
  }
  var mAbs = Math.max(100, Math.ceil(maxAbs / 100) * 100);
  function yWin(v) { return y1 - ph * Math.max(0, Math.min(1, v)); }
  function yEval(v) { var mid = (y0 + y1) / 2; return mid - (v / mAbs) * (ph / 2); }
  function yOf(v) { return evalMode ? yEval(v) : yWin(v); }
  function xOf(i) { return x0 + pw * ((i - 0.5) / Math.max(1, n)); }

  // Title
  ctx.fillStyle = INK;
  ctx.font = '700 30px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'left'; ctx.textBaseline = 'alphabetic';
  ctx.fillText(en ? (isBar ? 'Bar chart' : 'Line chart') + ' · ' + (evalMode ? 'Evaluation' : 'Win rate')
                  : ((isBar ? '柱状图' : '曲线图') + ' · ' + (evalMode ? '评估' : '胜率')), padL, 54);
  ctx.font = '400 19px "Segoe UI",system-ui,sans-serif';
  ctx.fillStyle = MUTED;
  ctx.textAlign = 'right';
  ctx.fillText(en ? ((mode === 'both' ? 'Black & White' : mode === 'black' ? 'Black only' : 'White only') +
                     ' · moves 1-' + n)
                  : ((mode === 'both' ? '黑白' : mode === 'black' ? '只黑' : '只白') +
                     ' · 第 1-' + n + ' 手'), x1, 54);

  // Legend
  var lx = padL, ly = 82;
  function legend(color, txt, x) {
    ctx.fillStyle = color; ctx.fillRect(x, ly - 12, 16, 16);
    ctx.fillStyle = INK; ctx.font = '600 18px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
    ctx.fillText(txt, x + 24, ly - 4);
    return x + 32 + ctx.measureText(txt).width;
  }
  lx = legend(BLACK, en ? 'Black' : '黑', lx);
  lx = legend(WHITE, en ? 'White' : '白', lx + 24);
  ctx.fillStyle = '#ff5a5a'; ctx.beginPath(); ctx.arc(lx + 30, ly - 4, 4, 0, Math.PI * 2); ctx.fill();
  ctx.fillStyle = INK; ctx.font = '600 18px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
  ctx.fillText(en ? 'Problem move' : '问题手', lx + 42, ly - 4);

  // Grid and Y axis
  var ticks = evalMode ? [-mAbs, -mAbs / 2, 0, mAbs / 2, mAbs] : [0, 0.25, 0.5, 0.75, 1];
  ticks.forEach(function (tv) {
    var yy = yOf(tv);
    ctx.strokeStyle = GRID; ctx.lineWidth = 1;
    ctx.beginPath(); ctx.moveTo(x0, yy + .5); ctx.lineTo(x1, yy + .5); ctx.stroke();
    ctx.fillStyle = MUTED; ctx.font = '400 16px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'right'; ctx.textBaseline = 'middle';
    var lab = evalMode ? ((tv > 0 ? '+' : '') + Math.round(tv)) : (Math.round(tv * 100) + '%');
    ctx.fillText(lab, x0 - 10, yy);
  });
  if (!evalMode) {
    ctx.strokeStyle = '#9aa4b2'; ctx.lineWidth = 1.4;
    ctx.beginPath(); ctx.moveTo(x0, y1 + .5); ctx.lineTo(x1, y1 + .5); ctx.stroke();
  } else {
    ctx.strokeStyle = '#9aa4b2'; ctx.lineWidth = 1.4;
    ctx.beginPath(); ctx.moveTo(x0, yOf(0) + .5); ctx.lineTo(x1, yOf(0) + .5); ctx.stroke();
  }

  var slot = pw / Math.max(1, n);
  var bw = Math.max(3, Math.min(26, slot * 0.62));

  if (isBar) {
    if (mode === 'both') {
      vals.forEach(function (v) {
        var cx = xOf(v.i);
        if (evalMode) {
          if (v.ev == null) return;
          var zy = yEval(0), yb = yEval(v.ev), yw = yEval(-v.ev);
          ctx.fillStyle = BLACK; ctx.fillRect(cx - bw / 2, Math.min(zy, yb), bw, Math.abs(yb - zy));
          ctx.fillStyle = WHITE; ctx.fillRect(cx - bw / 2, Math.min(zy, yw), bw, Math.abs(yw - zy));
        } else {
          if (v.wr == null) return;
          ctx.fillStyle = BLACK; ctx.fillRect(cx - bw / 2, y0, bw, ph * v.wr);
          ctx.fillStyle = WHITE; ctx.fillRect(cx - bw / 2, y0 + ph * v.wr, bw, ph * (1 - v.wr));
        }
      });
    } else {
      vals.forEach(function (v) {
        var want = (mode === 'black' && v.m.c === 1) || (mode === 'white' && v.m.c === 2);
        if (!want) return;
        var cx = xOf(v.i);
        if (evalMode) {
          if (v.ev == null) return;
          var mv = (mode === 'white') ? -v.ev : v.ev;
          var zy = yEval(0), yy = yEval(mv);
          ctx.fillStyle = (mode === 'white') ? WHITE : BLACK;
          ctx.fillRect(cx - bw / 2, Math.min(zy, yy), bw, Math.abs(yy - zy));
        } else {
          if (v.wr == null) return;
          var hgt = ph * ((mode === 'white') ? (1 - v.wr) : v.wr);
          ctx.fillStyle = (mode === 'white') ? WHITE : BLACK;
          ctx.fillRect(cx - bw / 2, y1 - hgt, bw, hgt);
        }
      });
    }
    // Top values (sparse at a readable density)
    var step = Math.max(1, Math.ceil(unitsStep(n, pw)));
    ctx.font = '700 17px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'center'; ctx.textBaseline = 'bottom';
    vals.forEach(function (v) {
      if (((v.i - 1) % step) !== 0 && v.i !== n) return;
      var txt = '';
      if (evalMode) {
        if (v.ev == null) return;
        txt = scoreTxt((mode === 'white') ? -v.ev : v.ev);
      } else {
        if (v.wr == null) return;
        txt = Math.round(((mode === 'white') ? 1 - v.wr : v.wr) * 100) + '%';
      }
      ctx.fillStyle = (v.m.c === 1) ? BLACK : WHITE;
      ctx.fillText(txt, Math.max(x0 + 14, Math.min(x1 - 14, xOf(v.i))), y0 - 8);
    });
  } else {
    // Curve: two series for Black / White (filtered by selection)
    function drawCurve(getVal, color) {
      ctx.beginPath();
      var started = false;
      vals.forEach(function (v) {
        var val = getVal(v);
        if (val == null) { started = false; return; }
        var px = xOf(v.i), py = yOf(val);
        if (!started) { ctx.moveTo(px, py); started = true; }
        else ctx.lineTo(px, py);
      });
      ctx.strokeStyle = color; ctx.lineWidth = 3; ctx.lineJoin = 'round'; ctx.lineCap = 'round';
      ctx.stroke();
      vals.forEach(function (v) {
        var val = getVal(v);
        if (val == null) return;
        ctx.beginPath(); ctx.arc(xOf(v.i), yOf(val), 3.2, 0, Math.PI * 2);
        ctx.fillStyle = color; ctx.fill();
      });
    }
    if (mode !== 'white') {
      drawCurve(function (v) {
        if (evalMode) return v.ev;
        return v.wr;
      }, BLACK);
    }
    if (mode !== 'black') {
      drawCurve(function (v) {
        if (evalMode) return (v.ev == null) ? null : -v.ev;
        return (v.wr == null) ? null : 1 - v.wr;
      }, WHITE);
    }
  }

  // X axis: move numbers
  var nx = Math.max(1, Math.ceil(n / 18));
  ctx.fillStyle = MUTED; ctx.font = '400 15px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'center'; ctx.textBaseline = 'top';
  for (var mi = 1; mi <= n; mi++) {
    if ((mi - 1) % nx !== 0 && mi !== n) continue;
    if (xOf(mi) < x0 + 8 || xOf(mi) > x1 - 8) continue;
    ctx.fillText(String(mi), xOf(mi), y1 + 10);
  }

  // Current-move marker (red dashed; explanation goes in the document caption to avoid covering the top values)
  if (n > 0) {
    var lastX = xOf(n);
    ctx.save();
    ctx.setLineDash([6, 4]);
    ctx.strokeStyle = '#ff5a5a'; ctx.lineWidth = 1.6;
    ctx.beginPath(); ctx.moveTo(lastX, y0 - 4); ctx.lineTo(lastX, y1); ctx.stroke();
    ctx.restore();
  }
  // Problem moves: red dots on top of bars / on the curve area, matching the legend
  vals.forEach(function (v) {
    if (!v.prob) return;
    var px = xOf(v.i);
    ctx.beginPath(); ctx.arc(px, y0 + 7, 4.2, 0, Math.PI * 2);
    ctx.fillStyle = '#ff5a5a'; ctx.fill();
  });

  // Footer
  ctx.fillStyle = '#9aa4b2'; ctx.font = '400 15px "Segoe UI",system-ui,sans-serif';
  ctx.textAlign = 'right'; ctx.textBaseline = 'bottom';
  ctx.fillText('Meter Gomoku · ' + new Date().toISOString().slice(0, 10), W - padR, H - 20);
  return cv.toDataURL('image/png');

  function unitsStep(count, width) {
    var sl = width / Math.max(1, count);
    return Math.max(34 / sl, count / 26, 1);
  }
}

function rvaBuildDocx() {
  var en = (typeof S !== 'undefined' && S.lang === 'en');
  var n = G.moves.length;
  var nb = 0, nw = 0, analyzed = 0, depthSum = 0, depthN = 0, depthMax = 0;
  for (var i = 1; i <= n; i++) {
    if (G.moves[i - 1].c === 1) nb++; else nw++;
    if (RVA.res[i]) {
      analyzed++;
      var dpD = +RVA.res[i].depth || 0;
      if (dpD > 0) { depthSum += dpD; depthN++; if (dpD > depthMax) depthMax = dpD; }
    }
  }
  var avgDepth = depthN ? (depthSum / depthN).toFixed(1) : '—';
  var now = new Date();
  function z2(v) { return (v < 10 ? '0' : '') + v; }
  var dateTxt = now.getFullYear() + '-' + z2(now.getMonth() + 1) + '-' + z2(now.getDate()) +
                ' ' + z2(now.getHours()) + ':' + z2(now.getMinutes());
  var fileStamp = now.getFullYear() + z2(now.getMonth() + 1) + z2(now.getDate()) + '-' +
                  z2(now.getHours()) + z2(now.getMinutes());

  var BLACK_C = '6C3FA8';
  var WHITE_C = '149BD7';
  var MUTED = '666666';

  // ---- Page 1: title / date / board PNG / position code ----
  var body = [];
  body.push(rvaDocxPara([rvaDocxRun('Meter Gomoku', { bold: true, size: 40, color: '1F3A5F' })],
                        { align: 'center', spaceAfter: 40 }));
  body.push(rvaDocxPara([rvaDocxRun(en ? 'Review Analysis Report' : '复盘分析报告',
                                    { bold: true, size: 28, color: '2E5A88' })],
                        { align: 'center', spaceAfter: 60 }));
  body.push(rvaDocxPara([rvaDocxRun(dateTxt, { size: 20, color: MUTED })],
                        { align: 'center', spaceAfter: 140 }));
  body.push(rvaDocxImage('rIdImg1', 5400000));
  body.push(rvaDocxPara([
    rvaDocxRun(rvaRepT('局面代码：', 'Position code: '), { bold: true, size: 20, color: '333333' }),
    rvaDocxRun(movesToCode(G.moves), { size: 20, font: 'Consolas' })
  ], { spaceBefore: 80, spaceAfter: 100 }));
  body.push(rvaDocxPara([
    rvaDocxRun(rvaRepT('手数统计：', 'Moves: '), { bold: true, size: 20, color: '333333' }),
    rvaDocxRun(rvaRepT('黑 ' + nb + ' 手 · 白 ' + nw + ' 手 · 已分析 ' + analyzed + ' 手',
                       'Black ' + nb + ' · White ' + nw + ' · analyzed ' + analyzed),
               { size: 20, color: '333333' })
  ], { spaceAfter: 60 }));
  body.push(rvaDocxPara([rvaDocxRun(rvaOpeningText(en),
                                    { size: 20, color: '333333' })], { spaceAfter: 60 }));
  var first3Txt = '';
  for (var f3 = 0; f3 < Math.min(3, n); f3++) {
    var fm3 = G.moves[f3];
    first3Txt += (f3 ? ' · ' : '') +
      (fm3.c === 1 ? rvaRepT('黑 ', 'B ') : rvaRepT('白 ', 'W ')) +
      coordName(fm3.x, fm3.y).toUpperCase();
  }
  if (first3Txt) {
    body.push(rvaDocxPara([
      rvaDocxRun(rvaRepT('前三手：', 'First three: '), { bold: true, size: 20, color: '333333' }),
      rvaDocxRun(first3Txt, { size: 20, color: '333333' })
    ], { spaceAfter: 60 }));
  }
  body.push(rvaDocxPara([rvaDocxRun(
    rvaRepT('分析引擎：Rapfi（每手 ' + RVA.secs + ' 秒）· 由 Meter Gomoku 自动生成',
            'Engine: Rapfi (' + RVA.secs + ' s per move) · generated by Meter Gomoku'),
    { size: 18, color: MUTED })], { spaceAfter: 0 }));
  body.push(rvaDocxPageBreak());

  // ---- From page 2: move-by-move table ----
  body.push(rvaDocxPara([rvaDocxRun(rvaRepT('逐手分析', 'Move-by-move analysis'),
                                    { bold: true, size: 30, color: '1F3A5F' })],
                        { spaceBefore: 0, spaceAfter: 100 }));
  var borders = '<w:tblBorders>' + ['top', 'left', 'bottom', 'right', 'insideH', 'insideV'].map(function (sd) {
    return '<w:' + sd + ' w:val="single" w:sz="4" w:space="0" w:color="B9C2CC"/>';
  }).join('') + '</w:tblBorders>';
  var tbl = ['<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/>' + borders +
             '<w:tblLayout w:type="fixed"/></w:tblPr>',
             '<w:tblGrid><w:gridCol w:w="560"/><w:gridCol w:w="600"/><w:gridCol w:w="700"/>' +
             '<w:gridCol w:w="880"/><w:gridCol w:w="860"/><w:gridCol w:w="1400"/>' +
             '<w:gridCol w:w="3980"/></w:tblGrid>'];
  var head = rvaDocxRow([
    rvaDocxCell(rvaRepT('手数', 'No.'), 560, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('走子', 'Side'), 600, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('坐标', 'Move'), 700, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('胜率', 'Win %'), 880, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('分数', 'Eval'), 860, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('动态变化', 'Change'), 1400, { bold: true, align: 'center', shade: 'DCEBF7' }),
    rvaDocxCell(rvaRepT('详细分析', 'Analysis'), 3980, { bold: true, align: 'center', shade: 'DCEBF7' })
  ]);
  tbl.push(head);

  var keyRows = [];
  var cntGood = 0, cntSteady = 0, cntInacc = 0, cntBlunder = 0;
  for (var mi = 1; mi <= n; mi++) {
    var m = G.moves[mi - 1];
    var d = RVA.res[mi] || null;
    var mv = rvaMoverVal(d, m);
    var pj = rvaPrevSameIdx(mi, m.c);
    var mvp = pj ? rvaMoverVal(RVA.res[pj], G.moves[pj - 1]) : null;
    var dWr = (mv.wr != null && mvp && mvp.wr != null) ? (mv.wr - mvp.wr) : null;
    var dEv = (mv.ev != null && mvp && mvp.ev != null) ? (mv.ev - mvp.ev) : null;
    var chg = [];
    if (dWr != null) chg.push(rvaRepT('胜率 ', 'Win ') + (dWr >= 0 ? '+' : '') +
                               (dWr * 100).toFixed(1) + '%');
    if (dEv != null) chg.push(rvaRepT('分数 ', 'Eval ') + (dEv >= 0 ? '+' : '') + Math.round(dEv));
    var tag = '';
    if (dWr != null) {
      if (dWr >= 0.05) { tag = rvaRepT('好棋', 'Good'); cntGood++; }
      else if (dWr <= -0.15) { tag = rvaRepT('失误', 'Blunder'); cntBlunder++; }
      else if (dWr <= -0.05) { tag = rvaRepT('疑问手', 'Inaccuracy'); cntInacc++; }
      else { tag = rvaRepT('平稳', 'Steady'); cntSteady++; }
    }
    var chgTxt = chg.length ? (chg.join(' · ') + (tag ? ' · ' + tag : '')) : '—';
    var anaTxt = '—';
    if (d) {
      var bits = [];
      if (d.depth) bits.push('d' + d.depth);
      if (d.nodes) bits.push(rvaFmtNodes(d.nodes));
      if (d.pv) bits.push(d.pv);
      anaTxt = bits.length ? bits.join(' · ') : (rvaRepT('已分析', 'Analyzed'));
    } else {
      anaTxt = rvaRepT('未分析', 'Not analyzed');
    }
    if (chg.length || tag) {
      keyRows.push({ i: mi, c: m.c, mv: mv, pv: mvp, dWr: dWr, dEv: dEv, tag: tag, line: d && d.pv ? d.pv : '' });
    }
    var sideTxt = (m.c === 1) ? rvaRepT('黑', 'Black') : rvaRepT('白', 'White');
    var rowCol = (m.c === 1) ? BLACK_C : WHITE_C;
    tbl.push(rvaDocxRow([
      rvaDocxCell(String(mi), 560, { align: 'center', color: rowCol }),
      rvaDocxCell([rvaDocxRun(sideTxt, { bold: true, size: 18, color: rowCol })],
                  600, { align: 'center' }),
      rvaDocxCell(coordName(m.x, m.y).toUpperCase(), 700, { align: 'center', color: rowCol }),
      rvaDocxCell(rvaWinTxt(mv.wr), 880, { align: 'center', color: rowCol }),
      rvaDocxCell(mv.ev == null ? '-' : scoreTxt(mv.ev), 860, { align: 'center', color: rowCol }),
      rvaDocxCell(chgTxt, 1400, { align: 'left', size: 17, color: rowCol }),
      rvaDocxCell(anaTxt, 3980, { align: 'left', size: 17, color: rowCol })
    ]));
  }
  tbl.push('</w:tbl>');
  body.push(tbl.join(''));
  body.push(rvaDocxPara([rvaDocxRun(' ', { size: 12 })], { spaceAfter: 0 }));

  // ---- Detailed analysis report ----
  body.push(rvaDocxPara([rvaDocxRun(rvaRepT('详细分析报告', 'Detailed report'),
                                    { bold: true, size: 30, color: '1F3A5F' })],
                        { spaceBefore: 160, spaceAfter: 100 }));

  var lastD = null, lastI = 0;
  for (var li = n; li >= 1; li--) {
    if (RVA.res[li] && typeof RVA.res[li].wr === 'number' && isFinite(RVA.res[li].wr)) {
      lastD = RVA.res[li]; lastI = li; break;
    }
  }
  var finalWr = lastD ? lastD.wr : null;
  var finalEv = lastD ? lastD.ev : null;
  var summary = rvaRepT(
    '本局共 ' + n + ' 手（黑 ' + nb + ' 手、白 ' + nw + ' 手），其中 ' + analyzed +
    ' 手有引擎分析结果。每手以「落子后轮到的一方」为分析对象，再换算成黑方胜率 / 黑方分数；表格中的胜率与分数为走子方自己的数值。',
    'The game has ' + n + ' moves (Black ' + nb + ', White ' + nw + '), ' + analyzed +
    ' of them with engine results. Each move is analyzed for the side to play after the move, then converted to Black win rate / Black eval; the table shows the mover\'s own values.');
  body.push(rvaDocxPara([rvaDocxRun(summary, { size: 21, color: '333333' })], { spaceAfter: 100 }));
  body.push(rvaDocxPara([rvaDocxRun(rvaRepT(
    '统计摘要：已分析 ' + analyzed + ' / ' + n + ' 手，平均深度 ' + avgDepth +
    '，最大深度 ' + (depthMax || '—') + '；好棋 ' + cntGood + ' 手、平稳 ' + cntSteady +
    ' 手、疑问手 ' + cntInacc + ' 手、失误 ' + cntBlunder + ' 手。',
    'Summary: analyzed ' + analyzed + ' / ' + n + ' moves, average depth ' + avgDepth +
    ', max depth ' + (depthMax || '—') + '; good ' + cntGood + ', steady ' + cntSteady +
    ', inaccuracies ' + cntInacc + ', blunders ' + cntBlunder + '.'),
    { size: 20, color: '333333' })], { spaceAfter: 100 }));

  if (finalWr != null) {
    var lead = rvaRepT('终局评估：黑方胜率 ', 'Final evaluation: Black win rate ');
    var lead2 = rvaRepT('，黑方分数 ', ', Black eval ');
    var lead3 = rvaRepT('（第 ' + lastI + ' 手后）。', ' (after move ' + lastI + ').');
    body.push(rvaDocxPara([
      rvaDocxRun(lead, { bold: true, size: 21, color: '333333' }),
      rvaDocxRun(rvaWinTxt(finalWr), { bold: true, size: 21, color: finalWr >= 0.5 ? BLACK_C : WHITE_C }),
      rvaDocxRun(lead2 + (finalEv == null ? '-' : scoreTxt(finalEv)) + lead3,
                 { size: 21, color: '333333' })
    ], { spaceAfter: 100 }));

    var verdict;
    if (finalWr >= 0.70) verdict = rvaRepT('黑方优势明显，白方需要在中后盘寻找反击机会。',
                                           'Black is clearly better; White needs a comeback in the middle/late game.');
    else if (finalWr >= 0.55) verdict = rvaRepT('黑方稍占上风，局面仍有较大变数。',
                                                'Black is slightly better; the position remains complex.');
    else if (finalWr >= 0.45) verdict = rvaRepT('双方基本均势，胜负取决于后续的细节处理。',
                                                'The position is roughly balanced; details will decide the game.');
    else if (finalWr >= 0.30) verdict = rvaRepT('白方稍占上风，黑方需要更积极的应对。',
                                                'White is slightly better; Black needs more active play.');
    else verdict = rvaRepT('白方优势明显，黑方需要寻找战术机会。',
                           'White is clearly better; Black needs tactical chances.');
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('结论：', 'Conclusion: '),
                                      { bold: true, size: 21, color: '333333' }),
                           rvaDocxRun(verdict, { size: 21, color: '333333' })], { spaceAfter: 120 }));
  } else {
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('尚无分析结果：先在复盘中点「开始分析」，再导出即可得到完整报告。',
                                               'No analysis results yet: run "Analyze" in the review app, then export again.'),
                                      { size: 21, color: MUTED })], { spaceAfter: 120 }));
  }

  keyRows.sort(function (a, b) { return Math.abs(b.dWr || 0) - Math.abs(a.dWr || 0); });
  var keyTop = keyRows.slice(0, 8);
  if (keyTop.length) {
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('关键手变化', 'Key move swings'),
                                      { bold: true, size: 24, color: '1F3A5F' })],
                          { spaceBefore: 100, spaceAfter: 80 }));
    keyTop.forEach(function (k) {
      var m2 = G.moves[k.i - 1];
      var sideTxt = (m2.c === 1) ? rvaRepT('黑', 'Black') : rvaRepT('白', 'White');
      var runs = [
        rvaDocxRun(rvaRepT('第 ' + k.i + ' 手 ', 'Move ' + k.i + ' '), { bold: true, size: 20, color: '333333' }),
        rvaDocxRun(sideTxt + ' ' + coordName(m2.x, m2.y).toUpperCase(),
                   { bold: true, size: 20, color: (m2.c === 1) ? BLACK_C : WHITE_C }),
        rvaDocxRun(en ? ': ' : '：', { size: 20, color: '333333' })
      ];
      if (k.pv && k.mv) {
        runs.push(rvaDocxRun(rvaRepT('胜率 ', 'Win ') +
                             (k.pv.wr == null ? '-' : rvaWinTxt(k.pv.wr)) + ' → ' +
                             rvaWinTxt(k.mv.wr) + rvaRepT('，分数 ', ', eval ') +
                             (k.pv.ev == null ? '-' : scoreTxt(k.pv.ev)) + ' → ' +
                             (k.mv.ev == null ? '-' : scoreTxt(k.mv.ev)) + (en ? '.' : '。'),
                             { size: 20, color: '333333' }));
      } else if (k.mv) {
        runs.push(rvaDocxRun(rvaRepT('胜率 ', 'Win ') + rvaWinTxt(k.mv.wr) +
                             rvaRepT('，分数 ', ', eval ') +
                             (k.mv.ev == null ? '-' : scoreTxt(k.mv.ev)) + (en ? '.' : '。'),
                             { size: 20, color: '333333' }));
      }
      if (k.tag) runs.push(rvaDocxRun(rvaRepT('判定：', 'Verdict: ') + k.tag + (en ? '.' : '。'),
                                      { size: 20, color: MUTED }));
      if (k.line) runs.push(rvaDocxRun(rvaRepT(' 引擎路线：', ' Line: ') + k.line,
                                       { size: 19, color: '555555', font: 'Consolas' }));
      body.push(rvaDocxPara(runs, { spaceAfter: 90 }));
    });
  }

  // ---- End of report ----
  body.push(rvaDocxPara([rvaDocxRun(
    rvaRepT('注：胜率为引擎在每手限定时间内的估计值，分数为黑方视角（正数黑优、负数白优）。报告由 Meter Gomoku 自动生成。',
            'Note: win rates are engine estimates within the per-move time limit; evals are from Black\'s point of view (positive = Black better). Generated by Meter Gomoku.'),
    { size: 18, color: MUTED })], { spaceBefore: 180, spaceAfter: 0 }));

  // ---- Trend-chart page: landscape, 0.5 cm left/right margins ----
  var hasChart = (analyzed > 0 && n > 0);
  if (hasChart) {
    body.push(rvaDocxSectionPortrait());
    body.push(rvaDocxPara([rvaDocxRun(rvaRepT('走势图', 'Trend chart'),
                                      { bold: true, size: 30, color: '1F3A5F' })],
                          { align: 'center', spaceAfter: 40 }));
    var chartDesc = rvaRepT(
      (RVA.chart === 'bar' ? '柱状图' : '曲线图') + ' · ' + (RVA.show === 'eval' ? '评估' : '胜率') +
      ' · ' + (RVA.mode === 'both' ? '黑白' : RVA.mode === 'black' ? '只黑' : '只白') +
      '（第 1-' + n + ' 手，红色虚线标记当前第 ' + n + ' 手）',
      (RVA.chart === 'bar' ? 'Bar chart' : 'Line chart') + ' · ' + (RVA.show === 'eval' ? 'Evaluation' : 'Win rate') +
      ' · ' + (RVA.mode === 'both' ? 'Black & White' : RVA.mode === 'black' ? 'Black only' : 'White only') +
      ' (moves 1-' + n + ', red dashed line marks current move ' + n + ')');
    body.push(rvaDocxPara([rvaDocxRun(chartDesc, { size: 20, color: MUTED })],
                          { align: 'center', spaceAfter: 60 }));
    body.push(rvaDocxImage2('rIdImg2', 10332720, 4003929, 'chart.png', 2));
  }

  var sect = hasChart
    ? '<w:sectPr><w:pgSz w:w="16838" w:h="11906" w:orient="landscape"/>' +
      '<w:pgMar w:top="720" w:right="283" w:bottom="720" w:left="283" ' +
      'w:header="440" w:footer="440" w:gutter="0"/></w:sectPr>'
    : '<w:sectPr><w:pgSz w:w="11906" w:h="16838"/>' +
      '<w:pgMar w:top="1134" w:right="1134" w:bottom="1134" w:left="1134" ' +
      'w:header="720" w:footer="720" w:gutter="0"/></w:sectPr>';
  var doc = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" ' +
    'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" ' +
    'xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing" ' +
    'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" ' +
    'xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture">' +
    '<w:body>' + body.join('') + sect + '</w:body></w:document>';

  var contentTypes = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">' +
    '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>' +
    '<Default Extension="xml" ContentType="application/xml"/>' +
    '<Default Extension="png" ContentType="image/png"/>' +
    '<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>' +
    '</Types>';
  var rels = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' +
    '<Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>' +
    '</Relationships>';
  var docRels = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' +
    '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' +
    '<Relationship Id="rIdImg1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/image" Target="media/board.png"/>' +
    '<Relationship Id="rIdImg2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/image" Target="media/chart.png"/>' +
    '</Relationships>';

  var pngUrl = rvaExportBoardPng();
  var png = rvaU8FromDataUrl(pngUrl);
  var chartPng = rvaU8FromDataUrl(rvaExportChartPng(en));
  var zip = rvaZipStore([
    { name: '[Content_Types].xml', data: new TextEncoder().encode(contentTypes) },
    { name: '_rels/.rels', data: new TextEncoder().encode(rels) },
    { name: 'word/document.xml', data: new TextEncoder().encode(doc) },
    { name: 'word/_rels/document.xml.rels', data: new TextEncoder().encode(docRels) },
    { name: 'word/media/board.png', data: png },
    { name: 'word/media/chart.png', data: chartPng }
  ]);
  var b64 = rvaB64FromU8(zip);
  return {
    name: 'Meter-analysis-' + fileStamp + '.docx',
    data: 'data:application/vnd.openxmlformats-officedocument.wordprocessingml.document;base64,' + b64,
    bytes: zip.length
  };
}

function rvaExportAnalysis() {
  if (!G.moves.length) { rvaStatus(rvaT('exportEmpty')); return; }
  var btn = rvaEl('rvaExport');
  if (btn) btn.disabled = true;
  rvaStatus(rvaT('exporting'));
  setTimeout(function () {
    try {
      var out = rvaBuildDocx();
      if (HOST) {
        tellHost({ type: 'saveDocx', name: out.name, data: out.data });
      } else {
        var a = document.createElement('a');
        a.href = out.data;
        a.download = out.name;
        document.body.appendChild(a);
        a.click();
        document.body.removeChild(a);
        rvaStatus(rvaT('exportOk', { p: out.name }));
      }
    } catch (e) {
      rvaStatus(rvaT('exportFail'));
      rvaLog(rvaRepT('导出失败：', 'Export failed: ') + (e && e.message ? e.message : e), true);
    }
    if (btn) btn.disabled = false;
  }, 20);
}

function rvaChartCss(name) {
  try { return getComputedStyle(document.body).getPropertyValue(name).trim() || '#888'; }
  catch (e) { return '#888'; }
}

function rvaTraceSmooth(ctx, pts) {
  if (!pts.length) return;
  ctx.beginPath();
  ctx.moveTo(pts[0].x, pts[0].y);
  if (pts.length === 1) { ctx.lineTo(pts[0].x + 0.1, pts[0].y); return; }
  for (var i = 0; i < pts.length - 1; i++) {
    var p0 = pts[i - 1] || pts[i], p1 = pts[i], p2 = pts[i + 1], p3 = pts[i + 2] || p2;
    ctx.bezierCurveTo(p1.x + (p2.x - p0.x) / 6, p1.y + (p2.y - p0.y) / 6,
                      p2.x - (p3.x - p1.x) / 6, p2.y - (p3.y - p1.y) / 6,
                      p2.x, p2.y);
  }
}

function rvaNiceMax(v) {
  if (!(v > 0) || !isFinite(v)) v = 100;
  var p = Math.pow(10, Math.floor(Math.log(v) / Math.LN10));
  var m = v / p;
  var k = (m <= 1) ? 1 : (m <= 2) ? 2 : (m <= 2.5) ? 2.5 : (m <= 5) ? 5 : 10;
  return k * p;
}
// Eval Y-axis ticks: show the score directly (large values use K), never the +M mate format
function rvaAxisScore(v) {
  var av = Math.abs(v);
  if (av < 0.5) return '0';
  var s = (av >= 1000) ? (Math.round(av / 100) / 10 + 'K') : String(Math.round(av));
  return (v > 0 ? '+' : '-') + s;
}

function rvaDrawChart() {
  var cv = rvaEl('rvaChart');
  if (!cv) return;
  var vw = (cv.parentElement ? cv.parentElement.clientWidth : 0) || cv.clientWidth || 0;
  if (vw < 20) vw = 320;
  var n = rvaAllMoves().length;
  var MV = rvaAllMoves();
  rvaRangeEnsure();
  var lo = n ? RVA.vA : 0, hi = n ? RVA.vB : 0;
  var units = n ? (hi - lo + 1) : 0;
  var barBoth = (RVA.chart === 'bar' && RVA.mode === 'both');
  // Interval window: the canvas fixed-fills the container, no horizontal scroll; up to 225 moves (detached window maximised can show all).
  var W = Math.round(vw);
  // Low resolution / short screens: chart scales with window height; in the detached window it fills the height directly
  var vh = window.innerHeight || 800;
  var H;
  if (RVC_MODE) H = Math.max(180, (cv.parentElement ? cv.parentElement.clientHeight : 0) || (vh - 150));
  else H = (vh < 700) ? 196 : (vh < 800 ? 236 : 276);
  cv.style.width = W + 'px';
  cv.style.height = H + 'px';
  var dpr = Math.max(2, window.devicePixelRatio || 1);
  var pixW = Math.round(W * dpr), pixH = Math.round(H * dpr);
  if (cv.width !== pixW) cv.width = pixW;
  if (cv.height !== pixH) cv.height = pixH;
  var ctx = cv.getContext('2d');
  if (!ctx) return;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);

  var evalMode = (RVA.show === 'eval');
  var barEvalOnly = (RVA.chart === 'bar' && evalMode && !barBoth);
  var padL = (barBoth && !evalMode) ? 10 : (evalMode ? 46 : 36);
  var padR = 12;
  var padT = (RVA.chart === 'bar') ? (barBoth ? 24 : (evalMode ? 22 : 20)) : 26;
  var padB = barBoth ? 46 : 44;
  var x0 = padL, x1 = W - padR, y0 = padT, y1 = H - padB;
  var pw = Math.max(20, x1 - x0), ph = Math.max(20, y1 - y0);
  var sub = rvaChartCss('--sub'), border = rvaChartCss('--border');

  function yPct(v) { return y1 - ph * Math.max(0, Math.min(1, v)); }

  // Curve + Show 'Score': reuse the trainer dashboard's fine dynamic Y axis (niceCurveScale + mate-compression band),
  // the top tick is the rounded max score, consistent with the trainer.
  var evRange = 100, evStep = 20;
  if (evalMode) {
    var mxE = 0;
    for (var mi = lo; mi <= hi; mi++) {
      var md = RVA.res[mi];
      if (!md || typeof md.ev !== 'number' || !isFinite(md.ev)) continue;
      if (Math.abs(md.ev) > RAPFI_EVAL_MAX) continue;
      mxE = Math.max(mxE, Math.abs(md.ev));
    }
    var ns = niceCurveScale(mxE || 100);
    evRange = ns.range; evStep = ns.step;
  }
  function yEval(v) {
    if (!isFinite(v)) v = 0;
    if (Math.abs(v) > RAPFI_EVAL_MAX) {
      var d = Math.max(0, Math.min(1,
        (Math.abs(v) - RAPFI_EVAL_MAX) / (RAPFI_MATE - RAPFI_EVAL_MAX)));
      var band = 0.08 * (1 - d);
      return y0 + ph * ((v > 0) ? band : (1 - band));
    }
    var t = (evRange - v) / (2 * evRange);
    return y0 + ph * Math.max(0, Math.min(1, t));
  }
  function yAxisVal(v) { return evalMode ? yEval(v) : yPct(v); }
  function yZero() { return evalMode ? yEval(0) : y1; }

  // Horizontal grid: win-rate 0 line thick, 50 line thin; eval 0 line thick
  ctx.font = '9px sans-serif';
  ctx.textBaseline = 'middle';
  var zeroLineDrawn = false;
  if (!evalMode) {
    for (var gi = 0; gi <= 4; gi++) {
      var gv = 1 - gi / 4, gy = yPct(gv);
      var isZero = (gi === 4);
      if (isZero) zeroLineDrawn = true;
      ctx.strokeStyle = isZero ? sub : border;
      ctx.globalAlpha = isZero ? 0.72 : 1;
      ctx.lineWidth = isZero ? 1.7 : 1;
      ctx.beginPath(); ctx.moveTo(x0, gy); ctx.lineTo(x1, gy); ctx.stroke();
      ctx.globalAlpha = 1;
      if (!barBoth) {
        ctx.fillStyle = sub;
        ctx.textAlign = 'right';
        ctx.fillText(Math.round(gv * 100) + '%', x0 - 6, gy);
      }
    }
  } else {
    var nt = Math.max(1, Math.round(evRange / evStep));
    for (var gk = -nt; gk <= nt; gk++) {
      var ge = gk * evStep;
      if (Math.abs(ge) < 1e-9) ge = 0;
      var gey = yEval(ge);
      var isZ = (ge === 0);
      if (isZ) zeroLineDrawn = true;
      ctx.strokeStyle = isZ ? sub : border;
      ctx.globalAlpha = isZ ? 0.72 : 1;
      ctx.lineWidth = isZ ? 1.7 : 1;
      ctx.beginPath(); ctx.moveTo(x0, gey); ctx.lineTo(x1, gey); ctx.stroke();
      ctx.globalAlpha = 1;
      ctx.fillStyle = sub;
      ctx.textAlign = 'right';
      ctx.fillText(rvaAxisScore(ge), x0 - 6, gey);
    }
  }

  if (!n) {
    ctx.fillStyle = sub;
    ctx.font = '11px sans-serif';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillText(rvaT('chartEmpty'), (x0 + x1) / 2, (y0 + y1) / 2);
    RVA.geo = null;
    rvaRangeSyncUI();
    return;
  }

  function xBarAt(i) { return x0 + (pw / Math.max(1, units)) * (i - lo + 0.5); }
  function xLineAt(i) { return units <= 1 ? x0 + pw / 2 : x0 + pw * ((i - lo) / (units - 1)); }
  var step = 1;
  [1, 2, 4, 5, 10, 20].some(function (s) { step = s; return units / s <= 10; });
  var problems = {};
  for (var qi = lo; qi <= hi; qi++) {
    var qd = RVA.res[qi];
    if (qd && qd.quality && qd.quality !== 'best' && qd.quality !== 'good') problems[qi] = 1;
  }

  ctx.font = '9px sans-serif';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
  // Black/white bar chart: move numbers are already under the bars, so do not repeat the global axis when there are few moves; use a stepped axis when dense
  var perBarNum = barBoth && units <= 20;
  if (!perBarNum) {
    var usedX = [];
    // Draw stepped move numbers first (prioritise 2/4/5 ticks so they are not squeezed out by problem moves)
    for (var pi = lo; pi <= hi; pi++) {
      if ((pi - lo) % step !== 0 && pi !== hi) continue;
      var tx = (RVA.chart === 'bar') ? xBarAt(pi) : xLineAt(pi);
      usedX.push(tx);
      ctx.fillStyle = problems[pi] ? '#ff5a5a' : sub;
      ctx.fillText(String(pi), tx, y1 + 7);
      if (problems[pi]) {
        ctx.beginPath();
        ctx.moveTo(tx - 3, y1 + 3);
        ctx.lineTo(tx + 3, y1 + 3);
        ctx.lineTo(tx, y1 - 1);
        ctx.closePath();
        ctx.fill();
      }
    }
    // Then add problem moves; in a narrow chart keep only those that do not overlap already drawn ticks
    for (var pj = lo; pj <= hi; pj++) {
      if (!problems[pj] || ((pj - lo) % step === 0) || pj === hi) continue;
      var px = (RVA.chart === 'bar') ? xBarAt(pj) : xLineAt(pj);
      var clash = false;
      for (var ux = 0; ux < usedX.length; ux++) if (Math.abs(px - usedX[ux]) < 13) { clash = true; break; }
      if (clash) continue;
      usedX.push(px);
      ctx.fillStyle = '#ff5a5a';
      ctx.fillText(String(pj), px, y1 + 7);
      ctx.beginPath();
      ctx.moveTo(px - 3, y1 + 3);
      ctx.lineTo(px + 3, y1 + 3);
      ctx.lineTo(px, y1 - 1);
      ctx.closePath();
      ctx.fill();
    }
  }
  RVA.geo = { x0: x0, x1: x1, y0: y0, y1: y1, n: n, lo: lo, hi: hi, units: units,
              pw: pw, ph: ph, pts: [], step: step };

  rvaRangeSyncUI();

  // In-chart slider: a rounded track + two sky-blue dots at the ends (diameter ~= track thickness).
  // Shows the last 12 moves by default; drag the dots outward to show more moves (up to 225).
  // The detached chart window leaves a gap at the bottom as thick as the track.
  var trackH = 8.75;
  var sy = RVC_MODE ? (H - trackH * 1.5) : (H - 9);
  var sx0 = x0 + 2, sx1 = x1 - 2;
  function sPos(i) {
    return n <= 1 ? (sx0 + sx1) / 2 : sx0 + (sx1 - sx0) * ((i - 1) / (n - 1));
  }
  function rrect(x, y, w, h, r) {
    if (w < 1) w = 1;
    r = Math.min(r, h / 2, w / 2);
    ctx.beginPath();
    ctx.moveTo(x + r, y);
    ctx.arcTo(x + w, y, x + w, y + h, r);
    ctx.arcTo(x + w, y + h, x, y + h, r);
    ctx.arcTo(x, y + h, x, y, r);
    ctx.arcTo(x, y, x + w, y, r);
    ctx.closePath();
  }
  ctx.save();
  rrect(sx0, sy - trackH / 2, sx1 - sx0, trackH, trackH / 2);
  ctx.fillStyle = 'rgba(127,127,127,.42)';
  ctx.fill();
  var hxA = sPos(lo), hxB = sPos(hi);
  if (hxB > hxA + 1) {
    rrect(hxA, sy - trackH / 2, hxB - hxA, trackH, trackH / 2);
    ctx.fillStyle = 'rgba(63,179,240,.52)';
    ctx.fill();
  }
  [hxA, hxB].forEach(function (hx) {
    ctx.beginPath();
    ctx.arc(hx, sy, 5.2, 0, Math.PI * 2);
    ctx.fillStyle = '#3fb3f0';
    ctx.fill();
    ctx.lineWidth = 1;
    ctx.strokeStyle = 'rgba(255,255,255,.92)';
    ctx.stroke();
  });
  ctx.restore();
  RVA.geo.slider = { y: sy, x0: sx0, x1: sx1, h: trackH, r: 6.3 };

  if (RVA.chart === 'line') {
    var BLK = '#7a5af8', WHT = '#7fd0f7';
    var ptsB = [], ptsW = [], pts = [];
    for (var i2 = lo; i2 <= hi; i2++) {
      var d2 = RVA.res[i2];
      if (!d2) continue;
      var xx = xLineAt(i2);
      var yyB, yyW;
      if (evalMode) {
        if (typeof d2.ev !== 'number' || !isFinite(d2.ev)) continue;
        yyB = yEval(d2.ev); yyW = yEval(-d2.ev);
      } else {
        if (typeof d2.wr !== 'number' || !isFinite(d2.wr)) continue;
        yyB = yPct(d2.wr); yyW = yPct(1 - d2.wr);
      }
      ptsB.push({ x: xx, y: yyB });
      ptsW.push({ x: xx, y: yyW });
      pts.push({ i: i2, x: xx, yB: yyB, yW: yyW });
    }
    RVA.geo.pts = pts;
    var baseY = evalMode ? yEval(0) : yPct(0.5);
    function areaFill(pts, color, alpha) {
      if (pts.length < 2) return;
      ctx.save();
      rvaTraceSmooth(ctx, pts);
      ctx.lineTo(pts[pts.length - 1].x, baseY);
      ctx.lineTo(pts[0].x, baseY);
      ctx.closePath();
      ctx.fillStyle = color;
      ctx.globalAlpha = alpha;
      ctx.fill();
      ctx.restore();
    }
    if (RVA.mode !== 'white') areaFill(ptsB, 'rgba(122,90,248,.16)', 1);
    if (RVA.mode !== 'black') areaFill(ptsW, 'rgba(127,208,247,.20)', 1);
    function strokeLine(pts, color) {
      if (!pts.length) return;
      ctx.save();
      rvaTraceSmooth(ctx, pts);
      ctx.strokeStyle = color;
      ctx.lineWidth = 2;
      ctx.lineJoin = 'round'; ctx.lineCap = 'round';
      ctx.stroke();
      ctx.restore();
    }
    if (RVA.mode !== 'white') strokeLine(ptsB, BLK);
    if (RVA.mode !== 'black') strokeLine(ptsW, WHT);

    // Every move point is labelled with win rate and score; on hover that point and its text enlarge
    function linePointLabel(p, ser, hot) {
      var d = RVA.res[p.i];
      if (!d) return;
      var wr = (typeof d.wr === 'number' && isFinite(d.wr)) ? d.wr : null;
      var ev = (typeof d.ev === 'number' && isFinite(d.ev)) ? d.ev : NaN;
      var wrTxt = (wr == null) ? '-' : (Math.round((ser === 'w' ? 1 - wr : wr) * 100) + '%');
      var evTxt = isFinite(ev) ? scoreTxt(ser === 'w' ? -ev : ev) : '-';
      var color = (ser === 'b') ? '#a08bff' : '#7fd0f7';
      var fs = hot ? 9.0 : 7.4;
      var y = (ser === 'b') ? p.yB : p.yW;
      var above = (ser === 'b');
      if (ser === 'b' && y < y0 + 24) above = false;
      if (ser === 'w' && y + (hot ? 26 : 18) > y1 - 2) above = true;
      // Dense mode shows only the hovered point's values, avoiding dozens of labels smearing together
      if (units > 22 && !hot) {
        ctx.beginPath();
        ctx.arc(p.x, y, 1.6, 0, Math.PI * 2);
        ctx.fillStyle = color;
        ctx.fill();
        return;
      }
      ctx.font = '700 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
      ctx.textAlign = 'center';
      ctx.textBaseline = above ? 'bottom' : 'top';
      ctx.fillStyle = color;
      // Pad text with a layer of chart background colour, hiding lines / area behind the glyphs to reduce overlap
      var halo = rvaChartCss('--chip');
      function putLineTxt(txt, ty) {
        ctx.strokeStyle = halo;
        ctx.lineWidth = hot ? 3.2 : 2.6;
        ctx.lineJoin = 'round';
        ctx.strokeText(txt, p.x, ty);
        ctx.fillText(txt, p.x, ty);
      }
      if (hot) {
        // Hover: enlarge that point's win rate and score together
        if (above) {
          putLineTxt(evTxt, y - 19);
          putLineTxt(wrTxt, y - 9);
        } else {
          putLineTxt(wrTxt, y + 9);
          putLineTxt(evTxt, y + 19);
        }
      } else {
        // Normally label only the currently 'displayed' selected point, avoiding the curve and enlarging the font
        putLineTxt(evalMode ? evTxt : wrTxt, above ? (y - 8) : (y + 8));
      }
      ctx.beginPath();
      ctx.arc(p.x, y, hot ? 4.2 : 1.9, 0, Math.PI * 2);
      ctx.fillStyle = color;
      ctx.fill();
      if (hot) {
        ctx.strokeStyle = 'rgba(255,255,255,.85)';
        ctx.lineWidth = 1;
        ctx.stroke();
      }
    }
    var hotI = RVA.hover, hotSer = RVA.hoverSeries;
    if (RVA.mode !== 'white') {
      pts.forEach(function (p) { linePointLabel(p, 'b', hotI === p.i && hotSer === 'b'); });
    }
    if (RVA.mode !== 'black') {
      pts.forEach(function (p) { linePointLabel(p, 'w', hotI === p.i && hotSer === 'w'); });
    }
    return;
  }

  // Bar chart (one column per move):
  // Both colours = each column represents just that move: upper segment Black (violet), lower segment White (sky blue), complementary fill to 100%;
  // above the column = that mover's own win rate / score; below the column = that move's number (Black violet / White sky blue);
  // wrap the whole column in a thin rectangle in the mover's colour (very small gap to the column).
  // Black only / White only = one column per move, drawing only that colour.
  var BW = '#7a5af8', WW = '#7fd0f7';
  var BWH = '#5a3ed8', WWH = '#4f9fd0';
  var slot = pw / Math.max(1, units);
  var bw = Math.max(2, Math.min(26, slot * 0.58));
  var hovI = RVA.hover;

  function barSetFont(fs) {
    ctx.font = '800 ' + fs.toFixed(1) + 'px "Segoe UI",system-ui,sans-serif';
  }
  function barFit(txts, maxW, maxFs) {
    var fs = maxFs || 8;
    barSetFont(fs);
    var w = 0;
    for (var t = 0; t < txts.length; t++) w = Math.max(w, ctx.measureText(txts[t]).width);
    while (fs > 5.6 && w > maxW) {
      fs -= 0.25;
      barSetFont(fs);
      w = 0;
      for (var t2 = 0; t2 < txts.length; t2++) w = Math.max(w, ctx.measureText(txts[t2]).width);
    }
    return fs;
  }
  function barPut(txt, cx, ty, color, baseline, fs) {
    if (fs) barSetFont(fs);
    ctx.fillStyle = color;
    ctx.textAlign = 'center';
    ctx.textBaseline = baseline || 'bottom';
    ctx.fillText(txt, cx, ty);
  }
  function barVal(d, wr, white) {
    if (!d) return '-';
    if (evalMode) {
      return (typeof d.ev === 'number' && isFinite(d.ev)) ? scoreTxt(white ? -d.ev : d.ev) : '-';
    }
    return (typeof wr === 'number' && isFinite(wr)) ? (Math.round(wr * 100) + '%') : '-';
  }
  // Top value row: score / win rate uniformly at the top of the Y axis (symmetric with move numbers at the bottom).
  // Only the mouse-selected move gets a thin frame; others show text only. When columns are too close, thin out by step;
  // once the user widens the adjustable slider (columns get wider) they automatically restore one by one.
  var valStep = Math.max(1, Math.ceil(30 / Math.max(1, slot)));
  function barValShown(i, hot) {
    return hot || (((i - lo) % valStep) === 0) || i === hi;
  }
  function barTopChip(txt, cx, color, hot) {
    if (!txt || txt === '-') return;
    var maxW = hot ? 48 : Math.max(20, Math.min(48, slot * valStep - 2));
    var fs = barFit([txt], maxW, hot ? 10.4 : 9.2);
    barSetFont(fs);
    var tw = ctx.measureText(txt).width;
    var tx = Math.max(2 + tw / 2, Math.min(W - 2 - tw / 2, cx));
    var cy = y0 - 10;
    if (hot) {
      var cw = tw + 3.6, chh = 11.4;
      var bx = Math.max(1, Math.min(W - cw - 1, cx - cw / 2));
      var by = cy - chh / 2;
      ctx.save();
      rrect(bx, by, cw, chh, 2.4);
      ctx.strokeStyle = color;
      ctx.globalAlpha = 0.95;
      ctx.lineWidth = 1;
      ctx.stroke();
      ctx.restore();
    }
    ctx.fillStyle = color;
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillText(txt, tx, cy + 0.3);
  }

  if (barBoth) {
    // One column per move; columns fill complementarily with 'Black violet on top, White sky blue on bottom'
    var maxLW = Math.max(18, slot - 3);
    var gap = 2;
    for (var i4 = lo; i4 <= hi; i4++) {
      var m4 = MV[i4 - 1];
      var d4 = RVA.res[i4] || null;
      var white4 = (m4.c === 2);
      var col4 = white4 ? WW : BW;
      var cx4 = xBarAt(i4);
      var hot4 = (hovI === i4);
      var wrB4 = (d4 && typeof d4.wr === 'number' && isFinite(d4.wr))
        ? Math.max(0, Math.min(1, d4.wr)) : null;
      // That mover's own win rate (Black / White complementary: White 35% <=> Black 65%)
      var wrM4 = (wrB4 == null) ? null : (white4 ? 1 - wrB4 : wrB4);
      var evB4 = (d4 && typeof d4.ev === 'number' && isFinite(d4.ev)) ? d4.ev : null;

      if (evalMode) {
        // Eval: the 0 line stays centred; Black score extends up, White score down (one above, one below from 0)
        if (evB4 == null) {
          ctx.fillStyle = 'rgba(127,127,127,.08)';
          ctx.fillRect(cx4 - bw / 2, y0, bw, ph);
        } else {
          var zy4 = yEval(0);
          var yb4 = yEval(evB4), yw4 = yEval(-evB4);
          ctx.fillStyle = hot4 ? BWH : BW;
          ctx.fillRect(cx4 - bw / 2, Math.min(zy4, yb4), bw, Math.abs(yb4 - zy4));
          ctx.fillStyle = hot4 ? WWH : WW;
          ctx.fillRect(cx4 - bw / 2, Math.min(zy4, yw4), bw, Math.abs(yw4 - zy4));
        }
      } else if (wrB4 == null) {
        ctx.fillStyle = 'rgba(127,127,127,.08)';
        ctx.fillRect(cx4 - bw / 2, y0, bw, ph);
      } else {
        ctx.fillStyle = hot4 ? BWH : BW;
        ctx.fillRect(cx4 - bw / 2, y0, bw, ph * wrB4);
        ctx.fillStyle = hot4 ? WWH : WW;
        ctx.fillRect(cx4 - bw / 2, y0 + ph * wrB4, bw, ph * (1 - wrB4));
      }

      // Wrap the whole column in a thin rectangle in the mover's colour (very small gap to the column)
      ctx.save();
      ctx.strokeStyle = col4;
      ctx.lineWidth = hot4 ? 1.1 : 0.8;
      if (hot4) { ctx.shadowColor = col4; ctx.shadowBlur = 3; }
      ctx.strokeRect(cx4 - bw / 2 - gap, y0 - gap, bw + gap * 2, ph + gap * 2);
      ctx.restore();

      // Values: win rate / score uniformly placed in a top row (thin frame), no longer attached to the column end
      var vTxt4 = '';
      if (d4) {
        if (evalMode) {
          if (evB4 != null) vTxt4 = scoreTxt(white4 ? -evB4 : evB4);
        } else if (wrM4 != null) {
          vTxt4 = barVal(d4, wrM4, white4);
        }
      }
      if (vTxt4 && barValShown(i4, hot4)) barTopChip(vTxt4, cx4, col4, hot4);

      // Below the column: move number; when dense, the global axis is already labelled every 4/5 moves, so only label the hovered column here
      if (perBarNum || hot4) {
        var fsN4 = barFit([String(i4)], maxLW, hot4 ? 11.4 : 10.2);
        barPut(String(i4), cx4, y1 + gap + 3, col4, 'top', fsN4);
      }
      // Problem moves: a small red dot on top of the column, the move number itself keeps the Black/White side colour
      if (problems[i4]) {
        ctx.beginPath();
        ctx.arc(cx4, y0 + 4, hot4 ? 2.8 : 2.2, 0, Math.PI * 2);
        ctx.fillStyle = '#ff5a5a';
        ctx.fill();
      }
    }
  } else {
    // Black only / White only: one column per move
    for (var i3 = lo; i3 <= hi; i3++) {
      var m3 = MV[i3 - 1];
      var d3 = RVA.res[i3];
      var cx3 = xBarAt(i3);
      var wanted = (RVA.mode === 'black' && m3.c === 1) ||
                   (RVA.mode === 'white' && m3.c === 2);
      if (!wanted) continue;
      var col3 = (RVA.mode === 'white') ? WW : BW;
      var hov3 = (hovI === i3);
      // Black only / White only: no whole-column outer frame, no whole-column base groove - only the column body remains
      if (hov3) {
        ctx.save();
        ctx.strokeStyle = col3;
        ctx.lineWidth = 1;
        ctx.shadowColor = col3;
        ctx.shadowBlur = 3;
        ctx.strokeRect(cx3 - bw / 2 - 2, y0 - 2, bw + 4, ph + 4);
        ctx.restore();
      }
      if (!d3) continue;

      if (evalMode) {
        var ev3 = (typeof d3.ev === 'number' && isFinite(d3.ev)) ? d3.ev : null;
        if (ev3 == null) continue;
        var mv3 = (RVA.mode === 'white') ? -ev3 : ev3;
        var ze3 = yEval(0), ye3 = yEval(mv3);
        ctx.fillStyle = hov3 ? (RVA.mode === 'white' ? WWH : BWH) : col3;
        ctx.fillRect(cx3 - bw / 2, Math.min(ze3, ye3), bw, Math.abs(ye3 - ze3));
        if (barValShown(i3, hov3)) barTopChip(scoreTxt(mv3), cx3, col3, hov3);
        continue;
      }

      if (typeof d3.wr !== 'number' || !isFinite(d3.wr)) continue;
      var wr = Math.max(0, Math.min(1, d3.wr));

      if (RVA.mode === 'black') {
        var h1 = ph * wr;
        ctx.fillStyle = hov3 ? BWH : BW;
        ctx.fillRect(cx3 - bw / 2, y1 - h1, bw, h1);
        if (barValShown(i3, hov3)) barTopChip(barVal(d3, wr, false), cx3, col3, hov3);
      } else {
        var h2 = ph * (1 - wr);
        ctx.fillStyle = hov3 ? WWH : WW;
        ctx.fillRect(cx3 - bw / 2, y1 - h2, bw, h2);
        if (barValShown(i3, hov3)) barTopChip(barVal(d3, 1 - wr, true), cx3, col3, hov3);
      }
    }
  }
}

function rvaSetHover(i, part, series) {
  i = i | 0; part = part || ''; series = series || '';
  var key = i + '|' + part + '|' + series;
  if (RVA._hoverKey === key) return;
  RVA._hoverKey = key;
  RVA.hover = i; RVA.hoverPart = part; RVA.hoverSeries = series;
  // Hover info is shown in line 1 of the top fixed info bar; after leaving the chart it returns to the last analyzed move's info
  RVA.hoverText = i ? rvaInfoTextFor(i) : '';
  rvaStatusRender();
  // Chart highlight + dashed frame on the corresponding stone on the board
  try { paint(); } catch (eP) {}
  rvaDrawChart();
}

function rvaHoverFromEvent(ev) {
  var cv = rvaEl('rvaChart'), g = RVA.geo;
  RVA.hoverPart = ''; RVA.hoverSeries = '';
  if (!cv || !g || g.n <= 0 || RVA._chartDrag) return 0;
  var r = cv.getBoundingClientRect();
  var mx = ev.clientX - r.left, my = ev.clientY - r.top;
  if (mx < g.x0 - 8 || mx > g.x1 + 8 || my < 0 || my > cv.clientHeight) return 0;
  if (g.slider && my > g.slider.y - 10) return 0;

  if (RVA.chart === 'bar') {
    var units = g.units || g.n;
    var lo = g.lo || 1;
    var slot = g.pw / Math.max(1, units);
    var u = Math.floor((mx - g.x0) / slot);
    if (u < 0) u = 0;
    if (u > units - 1) u = units - 1;
    var i = lo + u;
    var d = RVA.res[i];
    if (!d || !rvaWanted(rvaAllMoves()[i - 1])) return 0;
    RVA.hoverPart = (rvaAllMoves()[i - 1].c === 1) ? 'b' : 'w';
    RVA.hoverSeries = RVA.hoverPart;
    return i;
  }

  // Curve: only enlarge a point and its text when genuinely close to that move point
  var pts = g.pts || [];
  var bestD = 1e9, bestI = 0, bestSer = '';
  for (var k = 0; k < pts.length; k++) {
    var p = pts[k];
    if (RVA.mode !== 'white') {
      var db = Math.sqrt((mx - p.x) * (mx - p.x) + (my - p.yB) * (my - p.yB));
      if (db < bestD) { bestD = db; bestI = p.i; bestSer = 'b'; }
    }
    if (RVA.mode !== 'black') {
      var dw = Math.sqrt((mx - p.x) * (mx - p.x) + (my - p.yW) * (my - p.yW));
      if (dw < bestD) { bestD = dw; bestI = p.i; bestSer = 'w'; }
    }
  }
  if (bestI && bestD <= 14) {
    RVA.hoverPart = bestSer;
    RVA.hoverSeries = bestSer;
    return bestI;
  }
  return 0;
}

// ===== Per-move quality: first evaluate the 'position', then compare the actual move with the best move =====
// Analyse each position only once, to avoid the contradiction where analysing Black move i and White move i+1 separately makes both show 100%.
function rvaMoverWr(d, m) {
  if (!d || typeof d.wr !== 'number' || !isFinite(d.wr)) return null;
  return (m.c === 1) ? d.wr : (1 - d.wr);
}
function rvaFindCand(cands, x, y) {
  for (var i = 0; cands && i < cands.length; i++) {
    if (cands[i].x === x && cands[i].y === y) return cands[i];
  }
  return null;
}
function rvaCandWr(c) {
  if (!c) return null;
  if (c.wrKnown && typeof c.winrate === 'number' && isFinite(c.winrate)) return c.winrate;
  var e = evalNum(c.eval);
  if (isFinite(e)) return scoreWin(e);
  if (typeof c.winrate === 'number' && isFinite(c.winrate)) return c.winrate;
  return null;
}
function rvaFiveOnBoard(b, m) {
  if (!m) return 0;
  var dirs = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var d = 0; d < 4; d++) {
    var cnt = 1;
    for (var s = -1; s <= 1; s += 2) {
      var x = m.x + dirs[d][0] * s, y = m.y + dirs[d][1] * s;
      while (x >= 0 && x < N && y >= 0 && y < N && b[y][x] === m.c) {
        cnt++; x += dirs[d][0] * s; y += dirs[d][1] * s;
      }
    }
    if (cnt >= 5) return m.c;
  }
  return 0;
}
function rvaQualityOf(bestEv, playedEv, lossWr) {
  var M = RAPFI_MATE - 1000;
  if (isFinite(bestEv) && isFinite(playedEv)) {
    // Missing a forced win = losing move; giving away a win (turning a non-loss into a loss) = losing move (above the threshold table)
    if (bestEv >= M && playedEv < M) return 'losing';
    if (playedEv <= -M && bestEv > -M) return 'losing';
    // Both sides have a forced win: count 'won too slowly' as an inaccuracy (KataGo Utility's move-efficiency term)
    if (bestEv >= M && playedEv >= M) {
      var dBest = RAPFI_MATE - bestEv, dPlay = RAPFI_MATE - playedEv;
      if (dPlay > dBest + 5 && (lossWr == null || lossWr < 0.10)) return 'inacc';
    }
    // Both sides are lost: giving the win away faster than best is likewise marked an inaccuracy
    if (bestEv <= -M && playedEv <= -M) {
      var lBest = RAPFI_MATE - Math.abs(bestEv), lPlay = RAPFI_MATE - Math.abs(playedEv);
      if (lPlay < lBest - 5 && (lossWr == null || lossWr < 0.10)) return 'inacc';
    }
  }
  if (lossWr == null) return '';
  if (lossWr >= 0.90) return 'losing';
  if (lossWr >= 0.30) return 'severe';
  if (lossWr >= 0.20) return 'blunder';
  if (lossWr >= 0.10) return 'mistake';
  if (lossWr >= 0.05) return 'inacc';
  if (lossWr >= 0.02) return 'good';
  return 'best';
}
function rvaQualityText(q) { return q ? rvaT('q_' + q) : ''; }

// Organise the engine result at position k into 'Black win rate / Black score + best candidate'
function rvaMakePos(k, r, terminal) {
  var side = (k % 2 === 0) ? 1 : 2;
  if (terminal) {
    return { k: k, side: (terminal === 1) ? 2 : 1, cands: [], best: null, terminal: terminal,
             wrBlack: (terminal === 1) ? 1 : 0,
             evBlack: (terminal === 1) ? RAPFI_MATE : -RAPFI_MATE };
  }
  var cands = (r && r.candidates) ? r.candidates : [];
  // Empty board / opening: the engine sometimes returns only a best coordinate with no PV candidates (ok=1, cands=0).
  // Synthesise a placeholder candidate from best so move 1 can still establish the pre/post position chain.
  if (!cands.length && r && r.best && r.best.length === 2 &&
      r.best[0] >= 0 && r.best[1] >= 0) {
    cands = [{ x: r.best[0], y: r.best[1], winrate: null, wrKnown: false, eval: '',
               depth: r.depth || 0, nodes: r.nodeCount || 0, line: [] }];
  }
  if (!cands.length) return null;
  cands.forEach(function (c) { if (!c.wrKnown) c.winrate = rvaCandWr(c); });
  var best = cands[0];
  var sideUsed = (r && (r.side === 1 || r.side === 2)) ? r.side : side;
  var bw = rvaCandWr(best);
  var be = evalNum(best.eval);
  return { k: k, side: sideUsed, cands: cands, best: best, terminal: 0,
           wrBlack: (sideUsed === 1) ? bw : (1 - bw),
           evBlack: (sideUsed === 1) ? be : -be };
}

// Generate move i's result from 'position before the move k-1' and 'position after the move k'
function rvaBuildMoveRes(i) {
  var pre = RVA.pos[i - 1], post = RVA.pos[i];
  var m = G.moves[i - 1];
  if (!pre || !post || !m) return null;
  var bc = rvaFindCand(pre.cands, m.x, m.y);
  var playedWr = null, playedEv = NaN, playedPv = '', playedDepth = 0, playedNodes = 0;
  if (bc) {
    playedWr = rvaCandWr(bc);
    playedEv = evalNum(bc.eval);
    playedPv = (bc.line && bc.line.length) ? pvText(bc.line) : '';
    playedDepth = bc.depth || 0;
    playedNodes = bc.nodes || 0;
  } else if (post.terminal) {
    playedWr = (post.terminal === m.c) ? 1 : 0;
    playedEv = (post.terminal === m.c) ? RAPFI_MATE : -RAPFI_MATE;
  } else if (post.best) {
    // The actual move is not in the candidates: flip back from the opponent's viewpoint using 'the position after the move'
    playedWr = (typeof post.best.winrate === 'number') ? (1 - post.best.winrate) : null;
    playedEv = -evalNum(post.best.eval);
    playedPv = (post.best.line && post.best.line.length) ? pvText(post.best.line) : '';
    playedDepth = post.best.depth || 0;
    playedNodes = post.best.nodes || 0;
  }
  var bestWr = pre.best ? rvaCandWr(pre.best) : null;
  var bestEv = pre.best ? evalNum(pre.best.eval) : NaN;
  var lossWr = (bestWr != null && playedWr != null) ? Math.max(0, bestWr - playedWr) : null;
  var lossEv = (isFinite(bestEv) && isFinite(playedEv)) ? Math.max(0, bestEv - playedEv) : null;
  var q = rvaQualityOf(bestEv, playedEv, lossWr);
  return {
    i: i, wr: post.wrBlack, ev: post.evBlack,
    evTxt: isFinite(post.evBlack) ? scoreTxt(post.evBlack) : '-',
    depth: pre.best ? (pre.best.depth || 0) : 0,
    nodes: pre.best ? (pre.best.nodes || 0) : 0,
    pv: (pre.best && pre.best.line && pre.best.line.length) ? pvText(pre.best.line) : '',
    playedPv: playedPv, playedDepth: playedDepth, playedNodes: playedNodes,
    bestX: pre.best ? pre.best.x : -1, bestY: pre.best ? pre.best.y : -1,
    bestWr: bestWr, bestEv: bestEv, playedWr: playedWr, playedEv: playedEv,
    lossWr: lossWr, lossEv: lossEv, quality: q
  };
}
function rvaCheckProblem(i, m, d) {
  if (!d || !d.quality) return;
  if (d.quality === 'best' || d.quality === 'good') return;
  rvaLog(rvaT('logQuality', {
    i: i, c: rvaT(m.c === 1 ? 'blackWord' : 'whiteWord'),
    q: rvaQualityText(d.quality),
    loss: (d.lossWr == null) ? '-' : (d.lossWr * 100).toFixed(1),
    bx: (d.bestX >= 0) ? coordName(d.bestX, d.bestY).toUpperCase() : '-'
  }), true);
}
function rvaLogResult(i, m, d, c) {
  var wrTxt = (typeof d.wr === 'number' && isFinite(d.wr))
    ? (Math.round(d.wr * 1000) / 10 + '%') : '-';
  var depth = (c && c.depth) || 0;
  var nodes = (c && c.nodes) || 0;
  var pv = (c && c.line && c.line.length) ? pvText(c.line) : '';
  rvaLog(rvaT('logResult', {
    i: i, c: rvaT(m.c === 1 ? 'blackWord' : 'whiteWord'), depth: depth,
    nodes: rvaFmtNodes(nodes), wr: wrTxt, ev: d.evTxt, pv: pv ? ' · ' + pv : ''
  }));
}

function rvaRecordAnalysisDone() {
  try { batchSyncSelected(); } catch (e0) {}
  try { batchBoardHistory(true); } catch (e1) {}
  try { rvaSaveGameSoon(); } catch (e2) {}
}

async function rvaAnalyzeAll(auto) {
  // When the user clicks Analyze under the board / in the left dock, first pause the batch queue and analyze only the current game
  if (BATCH.running && !auto) {
    BATCH.pause = true; BATCH.paused = true;
    try { batchStartBtn(); batchMsg('已暂停批量分析，当前局面单独分析'); } catch (eB) {}
  }
  if (RVA.run) {
    RVA.stop = true;
    try { LocalAI.stopLane('main'); } catch (e) {}
    rvaStatus(rvaT('statusStopping'));
    rvaSyncPane();
    return;
  }
  if (RVA.anaOpen) {
    rvaStatus(rvaT('statusAnaOpenPause'));
    return;
  }
  rvaStopLiveAna();
  var n = G.moves.length;
  if (!n) { rvaStatus(rvaT('statusBoardEmpty')); return; }
  var secs = rvaClampSecs(rvaEl('rvaSecs') ? rvaEl('rvaSecs').value : RVA.secs);
  RVA.secs = secs;
  var from = rvaClampFrom(rvaEl('rvaFrom') ? rvaEl('rvaFrom').value : RVA.from);
  RVA.from = from;
  rvaSavePrefs();

  // Analyse by 'position': k=0 empty board, k=1 after move 1 ... each position is analysed only once.
  // Move i's displayed value = position value after move i; quality = gap between best move and actual move before the move.
  var needPos = {};
  for (var ti = from; ti <= n; ti++) {
    if (RVA.res[ti]) continue;
    if (!RVA.pos[ti - 1]) needPos[ti - 1] = 1;
    if (!RVA.pos[ti]) needPos[ti] = 1;
  }
  var todo = Object.keys(needPos).map(Number).sort(function (a, b) { return a - b; });
  function rvaBuildMissing() {
    var built = 0;
    for (var bi = from; bi <= n; bi++) {
      if (RVA.res[bi] || !G.moves[bi - 1]) continue;
      var rr = rvaBuildMoveRes(bi);
      if (!rr) continue;
      RVA.res[bi] = rr;
      built++;
      rvaLogResult(bi, G.moves[bi - 1], rr, (RVA.pos[bi - 1] && RVA.pos[bi - 1].best) || null);
      rvaCheckProblem(bi, G.moves[bi - 1], rr);
    }
    return built;
  }
  if (!todo.length) {
    var built0 = rvaBuildMissing();
    if (built0) { paint(); rvaDrawChart(); }
    RVA.lastCompleted = true;
    rvaSyncPane();
    rvaStatus(rvaT('statusUpToDate'));
    rvaRecordAnalysisDone();
    return;
  }

  rvaCancelAuto();
  RVA.run = true; RVA.stop = false;
  RVA.runStart = Date.now();
  RVA.lastCompleted = false;
  rvaStatusTickStart();
  rvaSyncPane();
  var done = 0, failed = 0;
  rvaLog(rvaT(auto ? 'logContinue' : 'logStart') +
         rvaT('logTodo', { n: todo.length, s: secs }));
  try {
    for (var k = 0; k < todo.length; k++) {
      if (RVA.stop) break;
      var pos = todo[k];
      var b = newBoard();
      for (var q = 1; q <= pos; q++) { var mm = G.moves[q - 1]; b[mm.y][mm.x] = mm.c; }
      var terminal = 0;
      if (pos > 0) {
        var lastM = G.moves[pos - 1];
        if (lastM && rvaFiveOnBoard(b, lastM)) terminal = lastM.c;
      }
      rvaStatus(rvaT('statusProgress', {
        i: Math.max(1, pos), n: n, k: k + 1, t: todo.length, s: secs
      }));
      var pr = null;
      if (!terminal) {
        try {
          // Send the board and clear the TT for each position separately, so the previous position's search state cannot affect this one
          pr = await LocalAI.analyze({
            board: b, moveList: [], matchMs: 600000, turnMs: Math.round(secs * 1000), timeUsedMs: 0,
            dyn: 0, topN: 12, rule: engineRule(), cid: 'rvap-' + pos, lane: 'main',
            side: (pos % 2 === 0) ? 1 : 2, liveId: LocalAI.nextLiveId(), tag: 'rva',
            exclusive: true, noPonder: true, clearHash: true
          }, Math.max(9000, Math.round(secs * 1000) + 9000));
        } catch (e) {
          failed++;
          rvaLog(rvaT('logMoveFail', { i: Math.max(1, pos) }));
          continue;
        }
        if (RVA.stop) break;
      }
      var pobj = rvaMakePos(pos, pr, terminal);
      if (!pobj) {
        failed++;
        rvaLog(rvaT('logMoveFail', { i: Math.max(1, pos) }));
        rvaStatus(rvaT('statusMoveFail', { i: Math.max(1, pos) }));
        continue;
      }
      RVA.pos[pos] = pobj;
      // Move pos's result = this position after the move
      if (pos >= from && pos >= 1 && !RVA.res[pos]) {
        var rr = rvaBuildMoveRes(pos);
        if (rr) {
          RVA.res[pos] = rr;
          done++;
          paint();
          rvaDrawChart();
          rvaLogResult(pos, G.moves[pos - 1], rr, (RVA.pos[pos - 1] && RVA.pos[pos - 1].best) || null);
          rvaCheckProblem(pos, G.moves[pos - 1], rr);
          var wrTxt = (rr.wr == null) ? '-' : (Math.round(rr.wr * 100) + '%');
          rvaStatus(rvaT('statusMoveDone', { i: pos, wr: wrTxt, ev: rr.evTxt }));
        }
      }
    }
  } finally {
    var wasStop = RVA.stop;
    if (RVA.runStart) { RVA.anaMs = (+RVA.anaMs || 0) + (Date.now() - RVA.runStart); RVA.runStart = 0; }
    RVA.run = false; RVA.stop = false;
    if (!wasStop) {
      RVA.everRan = true;
      RVA.lastCompleted = true;
    }
    rvaSyncPane();
    rvaStatusRender();
    rvaSetHover(0);
    var left = rvaMissingIndex();
    if (wasStop) {
      rvaStatus(rvaT('statusStoppedShort') + ' · ' + rvaT('logStopped', { n: done }));
      rvaLog(rvaT('logStopped', { n: done }));
    } else {
      var shortTxt = rvaT('statusDoneShort');
      if (failed) shortTxt += ' · ' + rvaT('failPart', { n: failed });
      if (left) shortTxt += ' · ' + rvaT('leftPart', { n: left });
      rvaStatus(shortTxt);
      rvaLog(rvaT('logDone', { n: done, fail: failed ? rvaT('failPart', { n: failed }) : '' }));
      // After this game's analysis (started under the board / left dock) finishes, record it in the batch list or history
      rvaRecordAnalysisDone();
    }
  }
}

function rvaStopLiveAna() {
  try {
    if (typeof LIVE_AN !== 'undefined' && LIVE_AN && LIVE_AN.on) {
      LIVE_AN.on = false;
      if (typeof liveAnaClear === 'function') liveAnaClear();
      if (typeof liveAnaUI === 'function') liveAnaUI();
    }
  } catch (e) {}
}

// Evaluate between Start analysis / Restart: insert the main software's whole analysis card below the key row.
// While expanded, pause review analysis; after collapsing, restore the analysable state.
function rvaToggleAna(force) {
  var host = rvaEl('rvaAnaHost');
  var card = document.querySelector('.card[data-id="analysis"]');
  var btn = rvaEl('rvaAnaBtn');
  if (!host || !card) return;
  var open = (typeof force === 'boolean') ? force : !RVA.anaOpen;
  RVA.anaOpen = open;
  if (open) {
    rvaCancelAuto();
    if (RVA.run) {
      RVA.stop = true;
      try { LocalAI.stopLane('main'); } catch (e) {}
    }
    card.hidden = false;
    card.style.display = '';
    card.classList.remove('collapsed');
    host.appendChild(card);
    var axOld = host.querySelector('.rva-ana-close');
    if (axOld) axOld.parentNode.removeChild(axOld);
    host.style.display = 'block';
    if (btn) { btn.textContent = rvaT('calcClose'); btn.classList.add('on'); }
    try { if (typeof rtRender === 'function') rtRender(); } catch (e) {}
    try { paint(); } catch (eP2) {}
    rvaSyncPane();
    rvaStatus(rvaT('statusAnaOpen'));
  } else {
    rvaStopLiveAna();
    host.style.display = 'none';
    if (btn) { btn.textContent = rvaT('calc'); btn.classList.remove('on'); }
    try { paint(); } catch (eP3) {}
    rvaSyncPane();
    rvaStatus(rvaT('statusAnaClosed'));
  }
}

function rvaClearAll() {
  if (RVA.run) { RVA.stop = true; try { LocalAI.stopLane('main'); } catch (e) {} }
  rvaCancelAuto();
  RVA.res = {};
  RVA.pos = {};
  RVA.everRan = false;
  RVA.lastCompleted = false;
  RVA.anaMs = 0; RVA.runStart = 0;
  RVA.vA = 0; RVA.vB = 0;
  RVA.scrollN = 0;
  RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
  G.board = newBoard();
  G.moves = []; G.redo = []; G.curve = []; G.heat = []; G.nums = [];
  G.over = false; G.review = null; G.missRings = []; G.navMark = null;
  try { localStorage.removeItem(RVA_GAME_KEY); } catch (eG) {}
  try { BATCH.sessName = ''; BATCH.sessDate = ''; BATCH.cur = null; BATCH.curHist = null; } catch (eB) {}
  RVA._openKey = '';
  rvaLogClear();
  rvaLog(rvaT('logCleared'));
  rvaSyncCode();
  paint();
  rvaDrawChart();
  rvaSyncPane();
  rvaStatus(rvaT('statusCleared'));
}

// New game: first save the current position into 'History and batch analysis', then clear the board and start a new game.
function rvaNewGame() {
  if (RVA.run) { RVA.stop = true; try { LocalAI.stopLane('main'); } catch (e0) {} }
  rvaCancelAuto();
  var had = !!(G.moves && G.moves.length);
  if (had) {
    var code = '';
    try { code = movesToCode(G.moves) || ''; } catch (e1) {}
    if (code) {
      var analyzed = !!(RVA.lastCompleted && RVA.res && Object.keys(RVA.res).length);
      var res = analyzed ? JSON.parse(JSON.stringify(RVA.res)) : null;
      if (BATCH.cur && batchCurMatches()) {
        // Already an entry in the list: update its status in place, do not create a duplicate game
        if (analyzed) { try { batchSyncSelected(); } catch (eS) {} }
        else {
          BATCH.cur.res = null; BATCH.cur.analyzed = false;
          try { batchSave(); batchRender(); } catch (eR2) {}
        }
      } else {
        var it = { id: batchNewId(), name: batchAutoName(), code: code,
          _mv: G.moves.map(function (m) { return [m.x, m.y, m.c]; }),
          res: res, analyzed: analyzed,
          rule: (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule : 0,
          created: Date.now(), date: batchDate(), running: false };
        BATCH.items.unshift(it);
        try {
          batchSave(); batchRender(); batchHistWrite(it);
          batchMsg('已保存上一局：' + it.name + (analyzed ? ' · 已分析' : ' · 未分析'));
        } catch (eB2) {}
      }
    }
  }
  rvaClearAll();
  BATCH.cur = null; BATCH.curHist = null;
  try { batchRender(); batchStartBtn(); } catch (eB3) {}
  if (had) rvaStatus(rvaT('statusCleared'));
}

// ---- Control bar under the board: previous / next / restart / rotate, flip and pan ----
function rvaNavBack() {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.moves.length) return;
  rvaCancelAuto();
  var before = G.moves.length;
  undoOne();
  if (G.moves.length === before) return;
  rvaSyncCode(); rvaDrawChart(); rvaSyncPane();
  rvaSaveGameSoon();
  rvaStatus(rvaT('statusPlaced', { n: G.moves.length }));
}
function rvaNavNext() {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.redo.length) return;
  rvaCancelAuto();
  var before = G.moves.length;
  redoOne();
  if (G.moves.length === before) return;
  // At move 38 the ring marks move 39, which is not on the board yet (the next entry on the redo stack).
  // At the end of history (redo empty) do not draw the ring. After panel / chart sync completes, redraw once more so the final frame's position is accurate.
  var nx = G.redo.length ? G.redo[G.redo.length - 1][0] : null;
  G.navMark = nx ? { x: nx.x, y: nx.y, c: nx.c } : null;
  RVA.hover = 0; RVA._hoverKey = ''; RVA.hoverText = ''; RVA.hoverPart = ''; RVA.hoverSeries = '';
  rvaSyncCode(); rvaDrawChart(); rvaSyncPane();
  paint();
  rvaSaveGameSoon();
  rvaStatusPlaced();
}
function rvaLayout(map) {
  if (RVA.run) { rvaStatus(rvaT('statusRunEdit')); return; }
  if (!G.moves.length) return;
  // Rotation / flip / shift are isomorphic transforms: each stone's win/loss rate is unchanged, so existing analysis stays valid
  if (layoutApply(map)) {
    rvaSyncCode(); rvaDrawChart(); rvaSyncPane(); rvaSaveGameSoon();
  }
}

function rvaOnBoardClick(ev) {
  var rect = els.board.getBoundingClientRect();
  var hit = cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
  if (!hit) return;
  if (G.board[hit.y][hit.x]) return;
  // Clicking an empty point during analysis: interrupt the current analysis immediately and place the stone, do not swallow the click.
  if (RVA.run) {
    RVA.stop = true;
    try { LocalAI.stopLane('main'); } catch (eStop) {}
  }
  rvaCancelAuto();
  if (!place(hit.x, hit.y)) return;
  // Draw the board frame right after placing (place already paints), refresh charts / left panel on the next task,
  // so the first move at startup is not slowed by later redraws.
  var placedN = G.moves.length;
  setTimeout(function () {
    rvaInvalidateFrom(placedN);
    rvaSyncCode();
    rvaDrawChart();
    rvaSyncPane();
    rvaSaveGameSoon();
    // Follow only the user's explicit command: no auto-analysis after placing, wait for the user to click Continue.
    rvaStatusPlaced();
  }, 0);
}

function rvcSendCmd(cmd) {
  if (!HOST || !cmd) return;
  try { tellHost({ type: 'chartCmd', cmd: cmd }); } catch (e) {}
}
function rvcApplySnap(sn) {
  if (!sn || typeof sn !== 'object') return;
  RVA._applyingSnap = true;
  G.moves = [];
  (sn.moves || []).forEach(function (a) {
    if (a && a.length >= 3) G.moves.push({ x: a[0] | 0, y: a[1] | 0, c: a[2] | 0 });
  });
  RVA.res = sn.res && typeof sn.res === 'object' ? sn.res : {};
  if (sn.mode === 'both' || sn.mode === 'black' || sn.mode === 'white') RVA.mode = sn.mode;
  if (sn.chart === 'bar' || sn.chart === 'line') RVA.chart = sn.chart;
  if (sn.show === 'win' || sn.show === 'eval') RVA.show = sn.show;
  if (typeof sn.label === 'boolean') RVA.label = sn.label;
  if (typeof sn.showNum === 'boolean') RVA.showNum = sn.showNum;
  RVA.run = !!sn.run;
  RVA.lastCompleted = !!sn.done;
  RVA.secs = +sn.secs || RVA.secs;
  RVA.from = +sn.from || 1;
  RVA.vA = +sn.a || 0; RVA.vB = +sn.b || 0;
  RVA.rvcSt1 = sn.st1 || '';
  RVA.rvcSt2 = sn.st2 || '';
  RVA.rvcSt3 = sn.st3 || '';
  RVA.rvcLang = (sn.lang === 'en') ? 'en' : 'zh';
  if (sn.lang === 'en' || sn.lang === 'zh') {
    S.lang = sn.lang;
    document.body.setAttribute('data-lang', S.lang);
  }
  document.title = 'Chart · Meter Gomoku 4.52';
  RVA.statusText = RVA.rvcSt1;
  var lb = rvaEl('rvaLog');
  if (lb) {
    lb.innerHTML = '';
    (sn.log || []).forEach(function (t) {
      var div = document.createElement('div');
      div.className = 'rva-log-line';
      div.textContent = t;
      lb.appendChild(div);
    });
    lb.scrollTop = lb.scrollHeight;
  }
  rvaStatusRender();
  rvaRangeEnsure();
  rvaRangeClamp();
  rvaDrawChart();
  RVA._applyingSnap = false;
}
function bootRvc() {
  var st = {};
  try { st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}') || {}; } catch (e0) {}
  if (st.theme) S.theme = st.theme;
  if (st.customBase) S.customBase = st.customBase;
  if (st.cssVars) { S.cssVars = st.cssVars; applyColorVars(st.cssVars); }
  if (st.lang === 'zh' || st.lang === 'en') S.lang = st.lang;
  applyFontVars();
  try { applyColors(); } catch (e1) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.setAttribute('data-lang', S.lang || 'zh');
  document.body.classList.add('rvc');
  document.title = 'Chart · Meter Gomoku 4.52';

  // Detached chart window: top info bar + the whole chart (including the in-chart slider), no keys / log.
  document.body.innerHTML =
    '<div class="rvc-only"><div class="rvc-head">' +
    '<div class="rvc-info" id="rvcInfo"></div>' +
    '<button type="button" class="rvc-pin" id="rvcPin" title="固定在最前">固定</button>' +
    '</div><div class="rvc-canvas"><canvas id="rvaChart"></canvas></div></div>';
  var rvcPin = rvaEl('rvcPin');
  if (rvcPin) rvcPin.addEventListener('click', function () {
    var on = !rvcPin.classList.contains('on');
    rvcPin.classList.toggle('on', on);
    rvcPin.title = on ? '取消固定（当前浮在最前）' : '固定在最前';
    if (HOST) {
      try { window.chrome.webview.postMessage({ type: 'chartPin', on: on }); } catch (eP) {}
    }
  });
  rvaBindChart();
  window.addEventListener('resize', function () { rvaDrawChart(); });
  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      var m = ev.data; if (!m) return;
      if (m.type === 'chartSync') rvcApplySnap(m.snap);
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  }
  bootDone();
}

function bootReviewAnalyze() {
  try {
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    if (st && (st.theme === 'light' || st.theme === 'dark' || st.theme === 'custom')) S.theme = st.theme;
    if (st && (st.customBase === 'light' || st.customBase === 'dark')) S.customBase = st.customBase;
    if (st && st.boardColor) S.boardColor = st.boardColor;
    if (st && st.pageBgColor) S.pageBgColor = st.pageBgColor;
    if (st && st.customColors) S.customColors = st.customColors;
    if (st && st.cssVars) { S.cssVars = st.cssVars; applyColorVars(st.cssVars); }
    if (st && st.uiFont) S.uiFont = st.uiFont;
    if (st && (st.lang === 'zh' || st.lang === 'en')) S.lang = st.lang;
    if (st && (st.rule === 0 || st.rule === 1 || st.rule === 2)) S.rule = st.rule;
    else { var rg = loadRuleGlobal(); if (rg !== null) S.rule = rg; }
    if (st && typeof st.showNum === 'boolean') RVA.showNum = st.showNum;
    if (st && typeof st.previewOn === 'boolean') S.previewOn = st.previewOn;
    if (st && typeof st.undoMark === 'boolean') S.undoMark = st.undoMark;
    if (st && typeof st.coordOn === 'boolean') RVA.coordOn = st.coordOn;
  } catch (e) {}
  applyFontVars();
  try { applyColors(); } catch (eC) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('rva');
  document.title = 'Review and analyze · Meter Gomoku Review';

  S.mode = 'place';
  S.aiB = false; S.aiW = false;
  S.rvNum = true;
  S.showNum = true;
  S.paused = false;

  grab();
  if (!G.board) G.board = newBoard();
  G.moves = []; G.redo = []; G.curve = []; G.heat = []; G.nums = [];
  G.review = null; G.missRings = []; G.over = false;

  if (els.dockL) {
    els.dockL.classList.add('has');
    els.dockL.style.setProperty('--dock-w', '324px');
    els.dockL.innerHTML = RVA_PANE_HTML;
  }
  rvaLoadPrefs();
  try { applyLang(); } catch (eL) {}
  rvaApplyLang();
  // Restore the board as early as possible and let it display first: the first move after startup need not wait for full init
  try { if (rvaRestoreGame()) rvaSyncCode(); } catch (eRg) {}
  rvaSyncCode();
  layoutBoard();
  paint();
  els.board.addEventListener('click', rvaOnBoardClick);
  rvaApplyShowOptions();
  rvaBindChart();
  var bsR = document.getElementById('btn_settings');
  if (bsR) bsR.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };
  var bsetR = document.getElementById('btn_set');
  if (bsetR && !bsetR.onclick) bsetR.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };

  LocalAI.boot();
  enginePrefEnsure();
  enginePrefApplyToS();
  applyEngineConfig();
  // The main software's Evaluate card: wire up button events first, move the whole block to the left panel when expanded
  try { wireAnalysis(); } catch (eWireAna) {}

  [].forEach.call(document.querySelectorAll('#rvaMode button'), function (b) {
    b.onclick = function () {
      RVA.mode = b.getAttribute('data-rvam') || 'both';
      RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
      rvaSavePrefs(); rvaSyncPane(); paint(); rvaDrawChart(); rvaBroadcastSoon();
    };
  });
  [].forEach.call(document.querySelectorAll('#rvaChartMode button'), function (b) {
    b.onclick = function () {
      RVA.chart = b.getAttribute('data-rvac') === 'line' ? 'line' : 'bar';
      RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
      rvaSavePrefs(); rvaSyncPane(); paint(); rvaDrawChart(); rvaBroadcastSoon();
    };
  });
  [].forEach.call(document.querySelectorAll('#rvaShow button'), function (b) {
    b.onclick = function () {
      RVA.show = b.getAttribute('data-rvas') === 'eval' ? 'eval' : 'win';
      rvaSavePrefs(); rvaSyncPane(); paint(); rvaDrawChart(); rvaBroadcastSoon();
    };
  });
  [].forEach.call(document.querySelectorAll('#rvaRule button'), function (b) {
    b.onclick = function () {
      var r = +b.getAttribute('data-rvar');
      if (r !== 0 && r !== 1 && r !== 2) r = 0;
      if (r === +S.rule) return;
      if (RVA.run) { RVA.stop = true; try { LocalAI.stopLane('main'); } catch (eR) {} }
      if (BATCH.running) { BATCH.pause = true; BATCH.paused = true; try { batchStartBtn(); } catch (eBP) {} }
      rvaCancelAuto();
      S.rule = r;
      rvaSaveRuleSetting(r);
      // Rule changed: evaluations of the same position are no longer comparable, clear the analysis cache
      RVA.pos = {}; RVA.res = {};
      RVA.anaMs = 0; RVA.runStart = 0;
      RVA.lastCompleted = false; RVA.everRan = false;
      RVA._hoverKey = ''; RVA.hover = 0; RVA.hoverPart = ''; RVA.hoverSeries = '';
      RVA.hoverText = '';
      rvaSyncPane(); paint(); rvaDrawChart();
      rvaStatus(rvaT('ruleChanged'));
    };
  });
  var detB = rvaEl('rvaDetach');
  if (detB) detB.onclick = function () { rvaOpenDetached(); };
  try { rvaBatchInit(); } catch (eBI) {}
  var numSw = rvaEl('rvaShowNum');
  if (numSw) numSw.onclick = function () {
    RVA.showNum = !RVA.showNum;
    rvaSavePrefs(); rvaSyncPane(); paint();
  };
  var labSw = rvaEl('rvaLabelSw');
  if (labSw) labSw.onclick = function () {
    RVA.label = !RVA.label;
    rvaSavePrefs(); rvaSyncPane(); paint();
  };
  var moreB = rvaEl('rvaMore');
  if (moreB) moreB.onclick = function () {
    // Same Settings window as the main software (review edition: no Game and no Window-Card-Display sections)
    if (HOST) { try { tellHost({ type: 'openSettings' }); } catch (eM) {} }
    else { try { window.open('calc.html?set=1&rva=1', '_blank', 'width=512,height=900'); } catch (eM2) {} }
  };
  var cpB = rvaEl('rvaCopy');
  if (cpB) cpB.onclick = rvaCopyCode;
  var psB = rvaEl('rvaPaste');
  if (psB) psB.onclick = rvaPasteCode;
  var codeTa = rvaEl('rvaCode');
  if (codeTa) {
    codeTa.addEventListener('keydown', function (e) {
      if (e.key === 'Enter') {
        e.preventDefault();
        rvaApplyCodeText(codeTa.value);
      }
    });
    // Paste directly into the code box: by default load the board as soon as pasting completes
    codeTa.addEventListener('paste', function () {
      setTimeout(function () { rvaApplyCodeText(codeTa.value); }, 0);
    });
  }
  var secEl = rvaEl('rvaSecs'), fromEl = rvaEl('rvaFrom');
  if (secEl) {
    secEl.onchange = function () {
      RVA.secs = rvaClampSecs(secEl.value);
      secEl.value = String(RVA.secs);
      rvaSavePrefs();
    };
  }
  if (fromEl) {
    fromEl.onchange = function () {
      RVA.from = rvaClampFrom(fromEl.value);
      fromEl.value = String(RVA.from);
      rvaSavePrefs();
    };
  }
  var runB = rvaEl('rvaRun');
  if (runB) runB.onclick = function () { rvaAnalyzeAll(); };
  var anaB = rvaEl('rvaAnaBtn');
  if (anaB) anaB.onclick = function () { rvaToggleAna(); };
  var clrB = rvaEl('rvaClear');
  if (clrB) clrB.onclick = rvaClearAll;

  // ---- Review control bar under the board (same buttons as the trainer) ----
  var rfoot = rvaEl('rvaFoot');
  if (rfoot) rfoot.hidden = false;
  var rRun = rvaEl('rvaBoardRun');
  if (rRun) rRun.onclick = function () { rvaAnalyzeAll(); };
  var rPrev = rvaEl('rvaPrev');
  if (rPrev) rPrev.onclick = rvaNavBack;
  var rNext = rvaEl('rvaNext');
  if (rNext) rNext.onclick = rvaNavNext;
  var rRst = rvaEl('rvaRestart');
  if (rRst) rRst.onclick = rvaNewGame;
  var rExp = rvaEl('rvaExport');
  if (rExp) rExp.onclick = rvaExportAnalysis;
  var rRot = rvaEl('rvaRot');
  if (rRot) rRot.onclick = function () { rvaLayout(ROT_CW); };
  var rMir = rvaEl('rvaMirror'), rShf = rvaEl('rvaShift');
  var mirPop = rvaEl('rvaMirrorPop'), shfPop = rvaEl('rvaShiftPop');
  if (rMir) rMir.onclick = function (e) {
    e.stopPropagation();
    if (shfPop) shfPop.hidden = true;
    if (mirPop) mirPop.hidden = !mirPop.hidden;
  };
  if (rShf) rShf.onclick = function (e) {
    e.stopPropagation();
    if (mirPop) mirPop.hidden = true;
    if (shfPop) shfPop.hidden = !shfPop.hidden;
  };
  var rvaMv = { rvaMvFv: FLIP_H, rvaMvFh: FLIP_V, rvaMvD1: DIAG_1, rvaMvD2: DIAG_2,
                rvaMvLeft: SHIFT_L, rvaMvUp: SHIFT_U, rvaMvDown: SHIFT_D, rvaMvRight: SHIFT_R };
  [].forEach.call(Object.keys(rvaMv), function (id) {
    var b = rvaEl(id);
    if (b) b.onclick = function () { rvaLayout(rvaMv[id]); };
  });
  var mvCl = rvaEl('rvaMvClose');
  if (mvCl) mvCl.onclick = function () { if (mirPop) mirPop.hidden = true; };
  var shCl = rvaEl('rvaShiftClose');
  if (shCl) shCl.onclick = function () { if (shfPop) shfPop.hidden = true; };
  document.addEventListener('click', function (e) {
    if (mirPop && !mirPop.hidden && !mirPop.contains(e.target) && e.target !== rMir) mirPop.hidden = true;
    if (shfPop && !shfPop.hidden && !shfPop.contains(e.target) && e.target !== rShf) shfPop.hidden = true;
  });
  // Restore last review: rule + board moves + existing analysis (restored early at startup, here only refresh the panel)
  rvaSyncPane();

  els.board.addEventListener('contextmenu', function (ev) {
    ev.preventDefault();
    if (RVA.run) { rvaStatus(rvaT('statusRunUndo')); return; }
    if (!G.moves.length) return;
    rvaCancelAuto();
    undoOne();
    rvaSyncCode();
    rvaDrawChart();
    rvaSyncPane();
    rvaSaveGameSoon();
    rvaStatus(rvaT('statusPlaced', { n: G.moves.length }));
  });
  bindBoardHover();
  window.addEventListener('beforeunload', function () { if (RVA_MODE) { try { rvaSaveGameNow(); } catch (eBU) {} } });
  document.addEventListener('visibilitychange', function () {
    if (RVA_MODE && document.visibilityState === 'hidden') { try { rvaSaveGameNow(); } catch (eVI) {} }
  });
  window.addEventListener('resize', function () {
    fitFont(); layoutBoard(); rvaDrawChart();
    try { if (RVA.indep) { rvaIndepAutoFit(); rvaIndepLayout(); } } catch (eIL) {}
  });
  if (window.ResizeObserver) {
    new ResizeObserver(function () {
      fitFont(); layoutBoard(); rvaDrawChart();
      try { if (RVA.indep) { rvaIndepAutoFit(); rvaIndepLayout(); } } catch (eIL2) {}
    }).observe(els.boardWrap);
  }
  window.addEventListener('keydown', function (e) {
    if (!RVA_MODE) return;
    var t = e.target;
    var inField = !!(t && t.tagName && /^(INPUT|SELECT|TEXTAREA)$/.test(t.tagName));
    var k = String(e.key).toLowerCase();
    // Ctrl+C / Ctrl+V: copy / paste a set-up position directly, no need to click the code box buttons
    if (!inField && e.ctrlKey && !e.altKey && !e.metaKey) {
      if (k === 'c') { e.preventDefault(); rvaCopyCode(); return; }
      if (k === 'v') { e.preventDefault(); rvaPasteCode(); return; }
    }
    if (inField || e.ctrlKey || e.altKey || e.metaKey) return;
    if (e.code === 'Space' || e.key === ' ') {
      e.preventDefault();
      rvaAnalyzeAll();
      return;
    }
    if (RVA.run) return;
    if (e.key === 'ArrowLeft' || k === 'a') { e.preventDefault(); rvaNavBack(); return; }
    if (e.key === 'ArrowRight' || k === 'd') { e.preventDefault(); rvaNavNext(); return; }
    if (e.key === 'ArrowUp' || k === 'w') {
      e.preventDefault();
      for (var w5 = 0; w5 < 5 && G.redo.length; w5++) rvaNavNext();
      return;
    }
    if (e.key === 'ArrowDown' || k === 's') {
      e.preventDefault();
      for (var s5 = 0; s5 < 5 && G.moves.length; s5++) rvaNavBack();
      return;
    }
    if (k === 'n') { e.preventDefault(); rvaClearAll(); return; }
    if (k === 'q') { e.preventDefault(); rvaLayout(ROT_CCW); return; }
    if (k === 'e') { e.preventDefault(); rvaLayout(ROT_CW); return; }
    if (k === 'z') {
      e.preventDefault();
      RVA.showNum = !RVA.showNum;
      rvaPersistShow(); rvaSavePrefs(); rvaSyncPane(); paint();
      return;
    }
    if (k === 'x') {
      e.preventDefault();
      RVA.coordOn = RVA.coordOn === false;
      rvaPersistShow(); paint();
      return;
    }
    if (k === 'c') {
      e.preventDefault();
      RVA.label = !RVA.label;
      rvaSavePrefs(); rvaSyncPane(); paint();
      return;
    }
  });

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      var m = ev.data; if (!m) return;
      if (m.type === 'engineOut' || m.type === 'engineAck' || m.type === 'engineAsk') {
        try { LocalAI.relay(m); } catch (eRly) {}
        return;
      }
      if (m.type === 'host') {
        G.host = { cpu: m.cpu || 4, threadsDefault: m.threadsDefault || 2, threadsMax: m.threadsMax || 3,
          memMB: m.memMB || 0, native: !!m.native, userThreads: m.userThreads | 0,
          userHashMB: m.userHashMB | 0, physCores: m.physCores || 0, memAvailMB: m.memAvailMB || 0,
          cpuName: m.cpuName || '', variant: m.variant || '' };
        return;
      }
      if (m.type === 'clip') {
        rvaApplyCodeText(m.text || '');
        return;
      }
      if (m.type === 'chartCmd') {
        rvaChartCmdApply(m.cmd);
        return;
      }
      if (m.type === 'chartReady') {
        if (RVA.detachTimer) { clearTimeout(RVA.detachTimer); RVA.detachTimer = 0; }
        rvaSetChartWin(true);
        return;
      }
      if (m.type === 'chartClosed') {
        if (RVA.detachTimer) { clearTimeout(RVA.detachTimer); RVA.detachTimer = 0; }
        rvaSetChartWin(false);
        return;
      }
      if (m.type === 'docxSaved') {
        if (m.ok) {
          rvaStatus(rvaT('exportOk', { p: m.path || '' }));
          rvaLog(rvaT('exportOk', { p: m.path || '' }));
        } else {
          rvaStatus(rvaT('exportFail'));
        }
        return;
      }
      if (m.type === 'uiTheme') {
        S.theme = (m.theme === 'light') ? 'light' : 'dark';
        document.body.setAttribute('data-theme', S.theme);
        if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }
        if (m.lang === 'zh' || m.lang === 'en') S.lang = m.lang;
        if (RVA.uiLang !== S.lang) {
          try { applyLang(); } catch (eL) {}
          try { rvaApplyLang(); } catch (eL2) {}
        }
        paint(); rvaDrawChart();
      } else if (m.type === 'setSync') {
        try { setPatchApply(m.patch || null); } catch (eS) {}
        // Display options: switches in Settings sync immediately to the review UI
        if (typeof S.showNum === 'boolean' && !!RVA.showNum !== !!S.showNum) {
          RVA.showNum = !!S.showNum;
          rvaSyncPane();
        }
        if (typeof S.coordOn === 'boolean') RVA.coordOn = S.coordOn;
        try { rvaApplyShowOptions(); } catch (eSO) {}
        try { paint(); } catch (eSP) {}
        try { rvaDrawChart(); } catch (eSD) {}
        // Language can only be changed in Settings; whichever listener applies the patch first, if it differs from the review window's current language, refresh the whole block
        if (RVA.uiLang !== S.lang) {
          try { rvaApplyLang(); } catch (eL) {}
          try { paint(); } catch (eP) {}
          try { rvaDrawChart(); } catch (eC) {}
        }
      }
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  } else {
    rvaStatus(rvaT('statusBrowser'));
  }
  layoutBoard();
  rvaDrawChart();
  rvaSyncCode();
  rvaStatus(rvaT('statusHint'));
  // The detached chart window was still open when review was last closed: restore silently (main window hides the chart, chart window shows itself)
  try {
    if (localStorage.getItem(RVA_CHART_KEY) === '1' && HOST) {
      setTimeout(function () { try { tellHost({ type: 'openChart' }); } catch (eCw) {} }, 260);
    }
  } catch (eCw2) {}
  bootDone();
}

try {
  window.__rvaProbe = {
    snap: function () {
      return { moves: G.moves.length, run: RVA.run, stop: RVA.stop,
               mode: RVA.mode, chart: RVA.chart, show: RVA.show, secs: RVA.secs,
               from: RVA.from, results: Object.keys(RVA.res).length };
    },
    drop: function (x, y) { return place(x, y, false); },
    analyze: function () { return rvaAnalyzeAll(); },
    stop: function () { if (RVA.run) { RVA.stop = true; try { LocalAI.stopLane('main'); } catch (e) {} } return true; },
    clear: function () { rvaClearAll(); return true; },
    state: RVA
  };
} catch (e) {}

// ---- review window (?rv=1): board only, recite / replay ----
function bootReview() {

  try {
    var rvst = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    if (rvst && (rvst.theme === 'light' || rvst.theme === 'dark' || rvst.theme === 'custom')) S.theme = rvst.theme;
    if (rvst && (rvst.customBase === 'light' || rvst.customBase === 'dark')) S.customBase = rvst.customBase;

    if (rvst && rvst.boardColor) S.boardColor = rvst.boardColor;
    if (rvst && rvst.pageBgColor) S.pageBgColor = rvst.pageBgColor;
    if (rvst && rvst.customColors) S.customColors = rvst.customColors;
    if (rvst && rvst.cssVars) { S.cssVars = rvst.cssVars; applyColorVars(rvst.cssVars); }

    if (rvst && typeof rvst.previewOn === 'boolean') S.previewOn = rvst.previewOn;
    if (rvst && typeof rvst.undoMark === 'boolean') S.undoMark = rvst.undoMark;

    if (rvst && typeof rvst.rvNum === 'boolean') S.rvNum = rvst.rvNum;
    if (rvst && rvst.uiFont) S.uiFont = rvst.uiFont;

    if (rvst && (rvst.lang === 'zh' || rvst.lang === 'en')) S.lang = rvst.lang;
  } catch (e) {}
  applyFontVars();

  window.addEventListener('storage', function (ev) {
    if (ev.key !== 'gbcalc.settings.v1' || !ev.newValue) return;
    try {
      var st = JSON.parse(ev.newValue);
      if (typeof st.previewOn === 'boolean' && st.previewOn !== S.previewOn) {
        S.previewOn = st.previewOn;
        paint();
      }
    } catch (e) {}
  });
  try { applyColors(); } catch (eRC) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('rv');
  document.title = T('rvWindow');
  grab();
  if (!G.board) G.board = newBoard();

  els.rvBar.hidden = false;
  els.board.addEventListener('click', onRvBoardClick);

  els.board.addEventListener('contextmenu', function (ev) {
    ev.preventDefault();
    if (G.review) { rvGoTo(G.review.k - 1); return; }
    undoOne();
  });
  bindBoardHover();
  window.addEventListener('resize', function () { fitFont(); layoutBoard(); visLayout(); });
  if (window.ResizeObserver) {
    new ResizeObserver(function () { fitFont(); layoutBoard(); }).observe(els.boardWrap);
  }

  els.btn_recite.onclick = startRecite;
  els.btn_replay.onclick = startReplay;
  els.btn_rv_prev.onclick = function () { rvGoTo(G.review ? G.review.k - 1 : 0); };
  els.btn_rv_next.onclick = function () {
    rvGoTo(G.review ? G.review.k + 1 : 0);
  };

  els.btn_rv_num.onclick = function () { S.rvNum = !S.rvNum; save(); syncRvNumBtn(); paint(); };

  els.btn_rv_play.onclick = function () { rvSetPlaying(!G.rvPlaying); };
  els.rvSpeed.onchange = function () {
    S.rvSpeedSec = +els.rvSpeed.value || 1;
    save();
    if (G.rvPlaying) rvSetPlaying(true);
  };
  els.btn_rv_exit.onclick = exitReview;

  window.addEventListener('keydown', function (e) {
    if (!RV_MODE) return;
    var t = e.target;
    if (t && t.tagName && /^(INPUT|SELECT|TEXTAREA)$/.test(t.tagName)) return;
    var kc = String(e.key || '').toLowerCase();
    var mod = e.ctrlKey || e.metaKey;

    if (!G.review) {
      if (e.key === 'ArrowLeft' || (mod && kc === 'z')) { undoOne(); e.preventDefault(); }
      else if (e.key === 'ArrowRight') { stepForward(); e.preventDefault(); }
      return;
    }
    var handled = true;

    if (mod && kc === 'z') {
      rvGoTo(G.review.k - 1);
    } else if (mod && kc === 'r') {
      rvSetPlaying(false);
      rvGoTo(0);
    } else if (e.key === 'ArrowLeft') {
      rvGoTo(G.review.k - 1);
    } else if (e.key === 'ArrowRight') {
      rvGoTo(G.review.k + 1);
    } else if (e.key === ' ' || e.code === 'Space') {
      if (G.review.kind === 'replay') rvSetPlaying(!G.rvPlaying);
    } else {
      handled = false;
    }
    if (handled) e.preventDefault();
  });
  els.btn_redo_rv.onclick = redoReview;
  els.btn_save_rv.onclick = savePos;

  els.btn_rv_hist.onclick = function () {
    if (els.drawer.hidden) openDrawer('hist'); else closeDrawer();
  };

  wireDrawer();
  wireAbout();

  hideReviewNav();
  setMissBox();
  els.rvMiss.title = T('reciteHint');
  layoutBoard();
  applyLang();
  refreshUI();

  function onRvHostMsg(ev) {
    var m = ev.data; if (!m) return;
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSR) {} return; }
    if (m.type === 'reviewData') reviewLoad(m.record || null);

    else if (m.type === 'histTxt') importHist(m.text == null ? '' : String(m.text));
    else if (m.type === 'histExported') toast(T('expDone').replace('{n}', String(m.n || 0)));

    else if (m.type === 'uiTheme') {
      S.theme = (m.theme === 'light') ? 'light' : 'dark';
      document.body.setAttribute('data-theme', S.theme);

      if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }

      if (m.lang === 'zh' || m.lang === 'en') { S.lang = m.lang; applyLang(); refreshRvUI(); }
      paint();
    }
  }

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onRvHostMsg(ev); } finally { tellHostDefer = false; }
    });

    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
  } else {

    var txt = null;
    try { txt = localStorage.getItem('gbcalc.review.pending'); } catch (e) {}
    try { localStorage.removeItem('gbcalc.review.pending'); } catch (e) {}
    if (txt) { try { reviewLoad(JSON.parse(txt)); } catch (e) {} }
  }
  bootDone();
}

function reviewLoad(rec) {
  var mv = ((rec && rec.moves) || []).map(function (a) {
    return { x: a[0], y: a[1], c: a[2] || 0 };
  }).filter(function (m) { return m.x != null && m.y != null; });
  var fromHist = !!(rec && rec.hist) && mv.length > 0;

  var egFirst = !!(rec && rec.vc) && mv.length > 0;

  var egLen = (rec && rec.eg && rec.egLen > 0) ? Math.min(rec.egLen, mv.length) : 0;
  G.rvRecord = rec || null;

  G.loaded = fromHist ? { moves: mv, src: (rec && rec.src) || 'local', egLen: egLen } : null;
  G.board = newBoard(); G.moves = []; G.heat = []; G.nums = []; G.curve = [];
  G.missRings = []; G.review = null; G.redo = []; G.over = false;
  if (egFirst || egLen > 0) {
    mv.slice(0, egFirst ? mv.length : egLen).forEach(function (m) {
      var c = m.c || 1;
      G.board[m.y][m.x] = c;
      G.moves.push({ x: m.x, y: m.y, c: c });
    });
  }
  hideReviewNav();
  setMissBox();
  if (els.rvGroup) els.rvGroup.hidden = !(fromHist || egFirst || egLen > 0);
  if (els.btn_recite) els.btn_recite.hidden = egFirst;

  if (HOST) tellHost({ type: 'reviewAck', moves: mv.length });
  paint();
  refreshUI();
}

function refreshRvUI() {
  var rvKind = G.review ? G.review.kind : '';
  if (els.btn_recite) els.btn_recite.classList.toggle('on', rvKind === 'recite');
  if (els.btn_replay) els.btn_replay.classList.toggle('on', rvKind === 'replay');
  if (els.rvBar) els.rvBar.classList.toggle('stepping', rvKind === 'replay');
  els.btn_redo_rv.textContent = T('redo');
  els.btn_save_rv.textContent = T('savePos');
  els.btn_rv_hist.textContent = T('history');
  syncRvNumBtn();

  els.t_history.textContent = T('history');
  els.t_saved.textContent = T('saved');
  els.dr_save.textContent = T('saveSel');
  els.dr_open.textContent = T('openSel');
  els.dr_exp.textContent = T('drExp');
  els.dr_imp.textContent = T('drImp');
  els.dr_del.textContent = T('delSel');
  els.dr_close.textContent = T('closeDr');
  if (els.dr_all) els.dr_all.textContent = drAllSelected() ? T('selNone') : T('selAll');

  if (els.btn_rv_play && !els.btn_rv_play.hidden)
    els.btn_rv_play.textContent = G.rvPlaying ? T('pause') : T('play');
  setMissBox();
}

function onRvBoardClick(ev) {
  var rect = els.board.getBoundingClientRect();
  var g = geom();
  var hit = cellAt(ev.clientX - rect.left, ev.clientY - rect.top);
  if (!hit) return;
  var x = hit.x, y = hit.y;
  if (G.review && G.review.kind === 'recite') { reciteStep(x, y); return; }
  if (G.review) return;
  if (G.board[y][x]) return;
  place(x, y);
  refreshUI();
}

function ensureLoadedForReview() {
  return !!(G.loaded && G.loaded.moves && G.loaded.moves.length);
}

function startReplay() {
  if (!ensureLoadedForReview()) return;
  var k0 = (G.loaded.egLen > 0) ? G.loaded.egLen : 0;
  G.review = { kind: 'replay', k: k0, miss: 0, missAt: {} };
  G.board = newBoard(); G.moves = []; G.missRings = [];
  els.btn_rv_prev.hidden = els.btn_rv_next.hidden = els.rvPos.hidden = els.btn_rv_exit.hidden = false;

  rvStopPlay();
  if (els.rvSpeed) els.rvSpeed.value = String(rvStepSec());
  if (els.btn_rv_play) els.btn_rv_play.hidden = false;
  if (els.rvSpeed) els.rvSpeed.hidden = false;
  applyReviewStep();
}

function startRecite() {
  if (!ensureLoadedForReview()) return;
  var k0 = (G.loaded.egLen > 0) ? G.loaded.egLen : 0;
  G.review = { kind: 'recite', k: k0, miss: 0, missAt: {} };
  G.board = newBoard(); G.moves = []; G.missRings = [];
  els.btn_rv_prev.hidden = els.btn_rv_next.hidden = els.rvPos.hidden = false;

  rvStopPlay();
  if (els.btn_rv_play) els.btn_rv_play.hidden = true;
  if (els.rvSpeed) els.rvSpeed.hidden = true;
  els.btn_rv_exit.hidden = false;
  setMissBox();
  applyReviewStep();
}

function rvStepSec() {
  var v = +S.rvSpeedSec;
  if (!(v >= 0.5) || !(v <= 5)) v = 1;
  return v;
}
function rvStepMs() { return Math.round(rvStepSec() * 1000); }

function rvGoTo(k) {
  if (!G.review) return;
  var total = (G.loaded && G.loaded.moves) ? G.loaded.moves.length : 0;
  var nk = Math.max(0, Math.min(total, k | 0));
  if (nk === G.review.k) return;
  G.review.k = nk;
  applyReviewStep();
  if (G.rvPlaying) rvSetPlaying(true);
}

function syncRvNumBtn() {
  if (!els.btn_rv_num) return;
  els.btn_rv_num.textContent = T('rvNum');
  els.btn_rv_num.classList.toggle('on', !!S.rvNum);
  els.btn_rv_num.title = T('rvNumHint') + ' · ' + T('rvKeyHint');
}
// The trainer's under-board 'Move #: on / off' button (on by default)
function syncTrainerNumBtn() {
  if (!els.btn_nums) return;
  var on = !!S.showNum;
  els.btn_nums.textContent = on ? T('numOn') : T('numOff');
  els.btn_nums.classList.toggle('numOn', on);
  els.btn_nums.classList.toggle('numOff', !on);
  els.btn_nums.setAttribute('aria-pressed', on ? 'true' : 'false');
}
function rvSetPlaying(on) {
  if (!G.review || G.review.kind !== 'replay') { rvStopPlay(); return; }
  G.rvPlaying = !!on;
  if (els.btn_rv_play) {
    els.btn_rv_play.textContent = G.rvPlaying ? T('pause') : T('play');
    els.btn_rv_play.classList.toggle('on', G.rvPlaying);
  }
  clearTimeout(G.rvTimer);
  if (!G.rvPlaying) { G.rvTimer = 0; return; }
  var step = function () {
    if (!G.review || G.review.kind !== 'replay' || !G.rvPlaying) return;
    if (G.review.k >= G.loaded.moves.length) { rvStopPlay(); return; }
    G.review.k++;
    applyReviewStep();
    G.rvTimer = setTimeout(step, rvStepMs());
  };
  G.rvTimer = setTimeout(step, rvStepMs());
}

function rvStopPlay() {
  G.rvPlaying = false;
  clearTimeout(G.rvTimer);
  G.rvTimer = 0;
  if (els.btn_rv_play) {
    els.btn_rv_play.textContent = T('play');
    els.btn_rv_play.classList.remove('on');
  }
}

function applyReviewStep() {
  if (!G.review) return;
  var mv = G.loaded.moves, k = G.review.k;
  G.board = newBoard(); G.moves = []; G.missRings = [];
  for (var i = 0; i < k && i < mv.length; i++) {
    var m = mv[i];
    G.board[m.y][m.x] = m.c;
    G.moves.push({ x: m.x, y: m.y, c: m.c });
  }
  var n = 0;
  for (var key in G.review.missAt) {
    var idx = +key;
    if (idx < k) { n++; G.missRings.push(G.review.missAt[key]); }
  }
  G.review.miss = n;
  els.rvPos.textContent = k + ' / ' + mv.length;
  setMissBox();
  paint();
  refreshUI();
}
function reciteStep(x, y) {
  var mv = G.loaded.moves, k = G.review.k;
  if (k >= mv.length) return;
  var want = mv[k];
  if (want.x === x && want.y === y) {
    G.review.k++;
    applyReviewStep();
    return;
  }

  G.review.missAt[k] = { x: x, y: y };
  G.review.k++;
  applyReviewStep();
}

function exitReview() {
  if (!G.review) return;
  G.review = null;
  G.missRings = [];
  hideReviewNav();
  setMissBox();
  G.board = newBoard(); G.moves = [];
  paint();
  refreshUI();
}

function redoReview() {
  G.review = null; G.missRings = [];
  G.board = newBoard(); G.moves = [];
  G.curve = []; G.heat = []; G.nums = [];
  G.over = false;
  hideReviewNav();
  setMissBox();
  paint();
  refreshUI();
}

function buildCode() {
  return movesToCode(G.moves);
}

// The code mirrors what is on screen, so rotating / mirroring the layout rewrites it too.
function syncCodeUI() {
  if (!els.inp_code || document.activeElement === els.inp_code) return;
  var txt = buildCode();
  if (els.inp_code.value !== txt) els.inp_code.value = txt;
}

function movesToCode(mv) {
  return (mv || []).map(function (m) {
    if (m == null) return '';
    var x = (m.x != null) ? m.x : m[0];
    var y = (m.y != null) ? m.y : m[1];
    if (x == null || y == null) return '';
    return coordName(x, y);
  }).join('');
}

function parseCode(txt) {
  var low = String(txt || '').trim().toLowerCase();
  var toks = low.match(/([a-z])(\d+)/g);
  if (!toks) return [];
  var mv = [], board = newBoard();
  for (var i = 0; i < toks.length; i++) {
    var tm = /([a-z])(\d+)/.exec(toks[i]);
    if (!tm) continue;
    var x = tm[1].charCodeAt(0) - 97;
    var y = N - parseInt(tm[2], 10);
    if (x < 0 || x >= N || y < 0 || y >= N) continue;
    if (board[y][x]) continue;
    var c = (mv.length % 2 === 0) ? 1 : 2;
    board[y][x] = c;
    mv.push([x, y, c]);
    if (winAt(board, x, y, c, exactFiveRule(c))) break;
  }
  return mv;
}

// Strict parsing: the whole text must consist of valid coordinates (spaces/commas/semicolons allowed as separators),
// used for Ctrl+V paste validation; any illegal fragment or repeated coordinate is invalid.
function parseCodeStrict(txt) {
  var s = String(txt || '').toLowerCase().replace(/[\s,;|]+/g, '');
  if (!s) return [];
  if (!/^([a-o](?:1[0-5]|[1-9]))+$/.test(s)) return null;
  var mv = [], board = newBoard(), seen = {};
  var re = /([a-o])(1[0-5]|[1-9])/g, m;
  while ((m = re.exec(s))) {
    var x = m[1].charCodeAt(0) - 97;
    var y = N - parseInt(m[2], 10);
    var key = x + ',' + y;
    if (seen[key]) return null;
    seen[key] = 1;
    var c = (mv.length % 2 === 0) ? 1 : 2;
    board[y][x] = c;
    mv.push([x, y, c]);
    if (winAt(board, x, y, c, exactFiveRule(c))) break;
  }
  return mv;
}

function loadFromCode(txt) {
  var mv = parseCode(txt);
  if (!mv.length) { setStat(null, T('codeBad')); return false; }
  openRecord({ ts: Date.now(), src: 'local', rule: S.rule, first: 'b', moves: mv });
  setStat(null, T('codeLoaded'));
  return true;
}

function applyCodeText(t) {
  var txt = String(t == null ? '' : t).trim();
  if (!txt) { setStat(null, T('clipEmpty')); return; }
  els.inp_code.value = txt;
  loadFromCode(txt);
}

function savePos() {
  var url;
  try {
    var code = buildCode();
    if (els.inp_code) els.inp_code.value = code;
    url = els.board.toDataURL('image/png');
  } catch (e) {
    setStat(null, T('posSaveFail') + (e && e.message ? '：' + e.message : ''));
    return;
  }
  var name = 'gomoku-' + G.moves.length + '-' + Date.now() + '.png';
  if (HOST) {
    tellHost({ type: 'savePng', name: name, data: url });
    return;
  }
  try {
    var a = document.createElement('a');
    a.href = url;
    a.download = name;
    document.body.appendChild(a); a.click();
    setTimeout(function () { a.remove(); }, 4000);
    setStat(null, T('posSaved'));
  } catch (e2) {
    setStat(null, T('posSaveFail') + (e2 && e2.message ? '：' + e2.message : ''));
  }
}

// Undo / step-back must not throw away static balance marks: keep their data and let paint()
// re-derive visibility, so the mark of an undone stone reappears (and the other one is untouched).
// Undoing PAST the position where the picks were generated drops the whole layer instead.
function anaResetKeepBal() {
  var keep = (G.ana.kind === 'bal' && G.ana.marks.length)
    ? { marks: G.ana.marks, rows: G.ana.rows, base: G.ana.balBase } : null;
  anaReset();
  if (keep && G.moves.length >= (keep.base != null ? keep.base : 0)) {
    G.ana.kind = 'bal';
    G.ana.marks = keep.marks;
    G.ana.rows = keep.rows;
    G.ana.balBase = keep.base;
  }
}

function undoOne() {
  if (G.review || openActive() || !G.moves.length) return;

  if (G.busy) {
    gAiGen++; G.busy = false; G.think = [];
  }
  var m = G.moves.pop();
  if (!m) return;
  G.navMark = null;
  G.board[m.y][m.x] = 0;
  G.redo.push([m]);
  G.over = false;
  G.curve = G.curve.filter(function (p) { return p.i < G.moves.length; });
  G.heat = []; G.nums = [];
  recomputeOver(); persistGame();
  anaResetKeepBal();
  liveAnaBoardChanged();
  // Mark the cell of the stone that was just undone and disappeared (an empty cell), not the new last move
  G.navMark = { x: m.x, y: m.y, c: m.c };
  paint(); refreshUI();
  refreshCoach();
}
function stepBack() {
  if (G.review || openActive() || !G.moves.length) return;

  var aiThinking = (S.mode === 'pve' && G.busy && isAiColor(curColor()));
  if (G.busy) {
    gAiGen++;
    G.busy = false;
    G.think = [];
  }
  var n = (S.mode === 'pve' && G.moves.length >= 2) ? 2 : 1;
  if (aiThinking) n = 1;
  var chunk = [];
  var gone = null;
  for (var i = 0; i < n && G.moves.length; i++) {
    var m = G.moves.pop();
    if (!gone) gone = m;   // The first pop is the stone with the highest number, the one that just disappeared
    G.board[m.y][m.x] = 0;
    chunk.unshift(m);
  }
  G.redo.push(chunk);
  G.over = false;
  G.curve = G.curve.filter(function (p) { return p.i < G.moves.length; });
  G.heat = []; G.nums = [];
  recomputeOver(); persistGame();
  anaResetKeepBal();
  liveAnaBoardChanged();
  G.navMark = gone ? { x: gone.x, y: gone.y, c: gone.c } : null;
  paint(); refreshUI();
  refreshCoach();
}
function stepForward() {
  if (G.review || openActive() || !G.redo.length) return;
  var chunk = G.redo.pop();
  chunk.forEach(function (m) { place(m.x, m.y, true); });
  recomputeOver(); persistGame();
  var lm = G.moves.length ? G.moves[G.moves.length - 1] : null;
  G.navMark = lm ? { x: lm.x, y: lm.y, c: lm.c } : null;
  paint(); refreshUI();
  refreshCoach();
}

function redoOne() {
  if (G.review || openActive() || !G.redo.length) return;
  var chunk = G.redo.pop();
  if (!chunk || !chunk.length) return;
  var first = chunk[0];
  if (chunk.length > 1) G.redo.push(chunk.slice(1));
  place(first.x, first.y, true);
  recomputeOver(); persistGame();
  var lm = G.moves.length ? G.moves[G.moves.length - 1] : null;
  G.navMark = lm ? { x: lm.x, y: lm.y, c: lm.c } : null;
  paint(); refreshUI();
  refreshCoach();
}

function ingestExternal(text) {
  var o;
  try { o = JSON.parse(text); } catch (e) { return false; }
  if (o && Array.isArray(o.records)) { o.records.forEach(function (r) { r.src = r.src || 'desktop'; addRecord(r); }); renderDrawer(); return true; }
  var mv = null;
  if (o && Array.isArray(o.moves)) {
    mv = o.moves.map(function (a) { return [a[0], a[1], a[2] || 0]; });
  } else if (o && (o.black || o.white)) {
    mv = [];
    var tmp = [];
    (o.black || []).forEach(function (p) { tmp.push({ x: p.x, y: p.y, c: 1 }); });
    (o.white || []).forEach(function (p) { tmp.push({ x: p.x, y: p.y, c: 2 }); });
    var bi = 0, wi = 0;
    var blacks = tmp.filter(function (p) { return p.c === 1; });
    var whites = tmp.filter(function (p) { return p.c === 2; });
    for (var i = 0; i < tmp.length; i++) {
      var takeBlack = (i % 2 === 0);
      var p = takeBlack ? blacks[bi++] : whites[wi++];
      if (!p) p = takeBlack ? whites[wi++] : blacks[bi++];
      if (!p) break;
      mv.push([p.x, p.y, p.c]);
    }
  }
  if (!mv || !mv.length) return false;

  if (o.vc) {

    S.egLocked = false; S.egBase = null;
    if (S.mode !== 'endgame') {
      S.mode = 'endgame';
      [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
        x.classList.toggle('on', x.getAttribute('data-mode') === 'endgame');
      });
      G.heat = []; G.nums = [];
      save();
    }
  } else if (S.mode !== 'place') {
    S.mode = 'place';
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
      x.classList.toggle('on', x.getAttribute('data-mode') === 'place');
    });
    G.heat = []; G.nums = [];
    save();
    refreshUI();
  }
  var rec = { ts: Date.now(), src: o.src || 'desktop', rule: (o.rule != null ? o.rule : S.rule),
              first: 'b', moves: mv, vc: !!o.vc };
  addRecord(rec);
  openRecord(rec);
  renderDrawer();

  if (o.vc) setTimeout(visVcArm, 450);
  return true;
}

var LAY_KEY = 'gbcalc.layout.v7';
function layKey() { return 'gbcalc.layout.v8'; }

// All cards move to one side in narrow windows; split left/right only when wide enough (user request):
// - wide window: order.L / order.R each keep a copy, cards split to either side of the board per user drag;
// - narrow window (< COMPACT_W): all cards merge to side (default L); persistence writes only side, never the merged result,
// so overriding the wide-window order restores the original left/right layout when the window is widened again.
var COMPACT_W = 1180;
var LAY_SIDE = 'L';
function isCompactLayout() {
  if (SET_MODE || LINK_MODE || RV_MODE || VIS_MODE) return false;
  return (window.innerWidth || document.documentElement.clientWidth || 0) < COMPACT_W;
}
function dockBySide(side) { return (side === 'R') ? els.dockR : els.dockL; }
function otherSide(side) { return (side === 'R') ? 'L' : 'R'; }
function mergeCardsToSide(side) {
  var tgt = dockBySide(side), other = dockBySide(otherSide(side));
  if (!tgt || !other) return;
  var cards = [];
  [els.dockL, els.dockR].forEach(function (d) {
    if (!d) return;
    [].forEach.call(d.children, function (c) {
      if (c.classList && c.classList.contains('card')) cards.push(c);
    });
  });
  cards.forEach(function (c) { tgt.appendChild(c); });
  LAY_SIDE = (side === 'R') ? 'R' : 'L';
}
function restoreWideOrder(l) {
  var order = (l && l.order) || {};
  ['dockL', 'dockR'].forEach(function (dn) {
    var list = order[dn === 'dockL' ? 'L' : 'R'];
    if (!list || !els[dn]) return;
    list.forEach(function (id) {
      var card = document.querySelector('.card[data-id="' + id + '"]');
      if (card) els[dn].appendChild(card);
    });
  });
}

function loadLayout() {
  try {
    var raw = localStorage.getItem(layKey());
    if (!raw) {
      var cands = ['gbcalc.layout.v7', 'gbcalc.layout.link.v1'];
      for (var i = 0; i < cands.length; i++) {
        var sv = localStorage.getItem(cands[i]);
        if (sv && sv.length > 2) { localStorage.setItem(layKey(), sv); raw = sv; break; }
      }
    }
    return raw ? JSON.parse(raw) : {};
  } catch (e) { return {}; }
}
function saveLayout(l) { try { localStorage.setItem(layKey(), JSON.stringify(l)); } catch (e) {} }

function syncDocks() {
  [els.dockL, els.dockR].forEach(function (dock) {
    if (!dock) return;

    var live = [].filter.call(dock.querySelectorAll('.card'), function (c) { return !c.hidden; });
    dock.classList.toggle('has', live.length > 0 || !!dock.querySelector('.cardbar'));
  });
}

function defaultLayout() {
  if (!els.dockR) return;

  ['engine'].forEach(function (id) {
    var c = document.querySelector('.card[data-id="' + id + '"]');
    if (c) els.dockL.appendChild(c);
  });
  CARD_IDS.forEach(function (id) {
    var c = document.querySelector('.card[data-id="' + id + '"]');
    if (c && c.parentNode !== els.dockR && c.parentNode !== els.dockL) els.dockR.appendChild(c);
  });
}

function defaultLayoutLink() {
  if (!els.dockL) return;
  ['engine', 'setup', 'analysis'].forEach(function (id) {
    var c = document.querySelector('.card[data-id="' + id + '"]');
    if (c) els.dockL.appendChild(c);
  });
}
// ---- card layout: docking, reorder, collapse, hide ----
// Link mode: collect every card into the left dock, so the empty right dock collapses to
// zero width and the board gets a wider viewport. Mirrors cardOrderBySelect()'s link test,
// so cards opened later from Settings land on the left too.
function cardsToLeftDock() {
  if (!els.dockL) return;
  [].forEach.call(document.querySelectorAll('.card'), function (c) {
    if (c.parentNode !== els.dockL) els.dockL.appendChild(c);
  });
}
function applyLayout() {
  var l = loadLayout();
  var order = l.order || {};
  var fresh = !order.L && !order.R;
  LAY_SIDE = (l.side === 'R') ? 'R' : 'L';

  restoreWideOrder(l);
  if (fresh) { if (linkSessionOn()) defaultLayoutLink(); else defaultLayout(); }

  var compact = isCompactLayout();
  if (compact) mergeCardsToSide(LAY_SIDE);
  document.body.classList.toggle('compactDock', compact);

  var col = l.collapsed || {};
  [].forEach.call(document.querySelectorAll('.card'), function (card) {
    setCardFolded(card, !!col[card.getAttribute('data-id')], true);
  });

  applyCardVis();
}
function persistLayout() {
  var l = loadLayout();
  var compact = isCompactLayout();
  if (compact) {
    // keep the wide-window order intact; only the compact side is stored
    l.side = LAY_SIDE;
    if (!l.order || (!l.order.L && !l.order.R)) {
      // no wide-window order yet: remember the factory split, not the merged single column
      l.order = { L: ['engine'], R: CARD_IDS.filter(function (id) { return id !== 'engine'; }) };
    }
  } else {
    l.order = {};
    ['dockL', 'dockR'].forEach(function (dn) {
      l.order[dn === 'dockL' ? 'L' : 'R'] = [].map.call(els[dn].querySelectorAll('.card'),
        function (c) { return c.getAttribute('data-id'); });
    });
  }

  l.collapsed = {};
  [].forEach.call(document.querySelectorAll('.card'), function (c) {
    if (c.classList.contains('collapsed')) l.collapsed[c.getAttribute('data-id')] = 1;
  });
  saveLayout(l);
  syncDocks();

  buildCardMenu();
}
// Window width crossing COMPACT_W: merge every card to the remembered side, or restore the
// wide-window two-column order. Never calls persistLayout (that would overwrite the wide order).
function syncResponsiveDock() {
  if (SET_MODE || LINK_MODE || RV_MODE || VIS_MODE) return;
  if (!els.dockL || !els.dockR) return;
  var compact = isCompactLayout();
  var was = document.body.classList.contains('compactDock');
  if (compact) {
    // merge whenever the columns are split (or the class was stale), not only when the right
    // dock holds a card: a right-side merge must also catch cards left on the other side
    var split = els.dockL.querySelector('.card') && els.dockR.querySelector('.card');
    if (!was || split) mergeCardsToSide(LAY_SIDE);
  } else if (was) {
    var l = loadLayout(), order = l.order || {};
    if (!order.L && !order.R) {
      // first boot while narrow: rebuild the standard two-column layout from scratch
      var eng = document.querySelector('.card[data-id="engine"]');
      if (eng && els.dockL) els.dockL.appendChild(eng);
      CARD_IDS.forEach(function (id) {
        if (id === 'engine') return;
        var c = document.querySelector('.card[data-id="' + id + '"]');
        if (c && els.dockR) els.dockR.appendChild(c);
      });
    } else {
      restoreWideOrder(l);
      var known = {};
      (order.L || []).concat(order.R || []).forEach(function (id) { known[id] = 1; });
      [].forEach.call(document.querySelectorAll('.card'), function (c) {
        if (!known[c.getAttribute('data-id')]) els.dockR.appendChild(c);
      });
    }
  }
  document.body.classList.toggle('compactDock', compact);
  syncDocks();
  buildCardMenu();
}

function setCardFolded(card, on, silent) {
  if (!card) return;
  card.classList.toggle('collapsed', !!on);
  if (!silent) layoutBoard();
}
function toggleCardFold(card) {
  if (!card) return;
  setCardFolded(card, !card.classList.contains('collapsed'));
  persistLayout();
}

var drag = null;
function initPanels() {
  [].forEach.call(document.querySelectorAll('.card'), function (card) {
    var h = card.querySelector('.card-h');
    if (h) h.addEventListener('mousedown', onCardDown);

    var dash = card.querySelector('.card-h .dash');
    if (dash) dash.addEventListener('click', function (e) {
      e.stopPropagation();
      toggleCardFold(card);
    });

    var pk = card.querySelector('.card-h .pinkey');
    if (pk) pk.addEventListener('click', function (e) {
      e.stopPropagation();
      var id = card.getAttribute('data-id');
      if (CARD_PIN[id]) {
        delete CARD_PIN[id];
        savePins();
        var v = cardVis(); v[id] = 0; save();
        applyCardVis(); layoutBoard();
      } else {
        CARD_PIN[id] = true;
        savePins();
        pinKeySync(pk, id);
      }
    });
  });
}
function onCardDown(e) {
  var card = e.target.closest('.card');
  if (!card) return;

  if (e.target.closest('button, input, select, a, .dash')) return;
  var r = card.getBoundingClientRect();
  var ph = document.createElement('div');
  ph.className = 'ph';
  ph.style.height = r.height + 'px';
  card.parentNode.insertBefore(ph, card);
  card.classList.add('floating');
  card.style.position = 'fixed';
  card.style.left = r.left + 'px';
  card.style.top = r.top + 'px';
  card.style.width = r.width + 'px';
  card.style.zIndex = 60;
  card.style.pointerEvents = 'none';
  document.body.classList.add('dragging');
  drag = { card: card, ph: ph, dx: e.clientX - r.left, dy: e.clientY - r.top,
           lastY: e.clientY, lastX: e.clientX };
  document.addEventListener('mousemove', onCardMove);
  document.addEventListener('mouseup', onCardUp);
  e.preventDefault();
}
function onCardMove(e) {
  if (!drag) return;
  drag.lastY = e.clientY; drag.lastX = e.clientX;
  drag.card.style.left = (e.clientX - drag.dx) + 'px';
  drag.card.style.top = (e.clientY - drag.dy) + 'px';
  var tgt = els.dockR;
  if (isCompactLayout() && els.boardWrap) {
    // narrow window: dropping on either side of the BOARD picks that dock; all cards follow on drop
    var br = els.boardWrap.getBoundingClientRect();
    tgt = dockBySide(e.clientX < (br.left + br.right) / 2 ? 'L' : 'R');
  } else {
    var docks = [els.dockL, els.dockR], best = 1e9;
    docks.forEach(function (d) {
      var r = d.getBoundingClientRect(), cx = (r.left + r.right) / 2;
      var dist = Math.abs(e.clientX - cx);
      if (dist < best) { best = dist; tgt = d; }
    });
  }
  var kids = [].filter.call(tgt.children, function (c) {
    return c.classList.contains('card') || c.classList.contains('ph');
  });
  var ref = null;
  for (var i = 0; i < kids.length; i++) {
    var r = kids[i].getBoundingClientRect();
    if (e.clientY < (r.top + r.bottom) / 2) { ref = kids[i]; break; }
  }
  if (drag.ph.parentNode !== tgt || drag.ph.nextSibling !== ref) tgt.insertBefore(drag.ph, ref);
}
function insertCardAtY(tgt, card, y) {
  var kids = [].filter.call(tgt.children, function (c) { return c.classList.contains('card'); });
  var ref = null;
  for (var i = 0; i < kids.length; i++) {
    var r = kids[i].getBoundingClientRect();
    if (y < (r.top + r.bottom) / 2) { ref = kids[i]; break; }
  }
  tgt.insertBefore(card, ref);
}
function onCardUp() {
  if (!drag) return;
  var card = drag.card, ph = drag.ph, lastY = drag.lastY;
  card.classList.remove('floating');
  card.style.position = ''; card.style.left = ''; card.style.top = '';
  card.style.width = ''; card.style.zIndex = ''; card.style.pointerEvents = '';
  document.body.classList.remove('dragging');

  var droppedSide = (ph.parentNode === els.dockR) ? 'R' : (ph.parentNode === els.dockL ? 'L' : '');
  var compactCross = isCompactLayout() && droppedSide && droppedSide !== LAY_SIDE;
  if (compactCross) {
    // "move to the other side" in a narrow window moves EVERY card there, and remembers the side
    LAY_SIDE = droppedSide;
    var tgt = dockBySide(droppedSide), other = dockBySide(otherSide(droppedSide));
    [].forEach.call(other.querySelectorAll('.card'), function (c) { tgt.appendChild(c); });
    if (ph.parentNode) ph.parentNode.removeChild(ph);
    insertCardAtY(tgt, card, lastY);
  } else {
    ph.parentNode.insertBefore(card, ph);
    if (ph.parentNode) ph.parentNode.removeChild(ph);
  }
  document.removeEventListener('mousemove', onCardMove);
  document.removeEventListener('mouseup', onCardUp);
  drag = null;
  layoutBoard(); persistLayout();
}

function applyLang() {
  var d = I18N[S.lang];
  // 2026-10-31: <... data-i18n="key"> is the declarative form used by the static markup. Nothing
  // used to apply it, so a handful of labels (e.g. the balance-point caption) stayed Chinese in
  // the English UI. Apply it generically: text from `key`, tooltip from `key` + "Ttl" when present.
  try {
    [].forEach.call(document.querySelectorAll('[data-i18n]'), function (el) {
      var k = el.getAttribute('data-i18n');
      if (d[k] !== undefined) el.textContent = d[k];
      if (d[k + 'Ttl'] !== undefined) el.title = d[k + 'Ttl'];
    });
  } catch (eI18N) {}
  ['title','setup','mode','side','turn','rule','cores','hash','variant','weights','candRange','multiPv','maxDepth','maxNodes','heat','heatHint',
   'showNum','showNumHint','showLog','showLogHint','showCode','showCodeHint',
   'showCoord','showCoordHint','bgThink','preview','previewHint','undoMark','undoMarkHint','engine','depth','speed','nodes','time','eval','best','curve',
   'blackCurve','whiteCurve','curveHint','reciteHint','code','drTip',
   'heatBest','heatGood','heatFair','heatPoor','coach','coachHint',
   'swapTtl','swapFirst','swapSecond',
   'secGame','secEngine','secView','secCode'].forEach(function (k) {
    var el = els['t_' + k];
    if (el) el.textContent = d[k];
  });
  try { dashEvalRefresh(); } catch (eEV) {}
  try { rtRender(); } catch (eRT) {}
  try { if (els.t_bgThinkHint) els.t_bgThinkHint.removeAttribute('data-base'); } catch (eBH1) {}
  try { bgThinkHintSync(); } catch (eBH2) {}
  els.btn_reset.textContent = d.reset;
  els.btn_pause.textContent = S.paused ? '▶' : '❚❚';
  els.btn_pause.title = S.paused ? (aiVsAi() ? d.spResume : d.resume)
                                 : (aiVsAi() ? d.spPause : d.assistHint);

  els.btn_prev.title = d.prev;
  els.btn_next.title = d.next;
  els.btn_rot.title = d.rotTtl;
  els.btn_mirror.title = d.mirrorTtl;
  els.btn_shift.title = d.shiftBtnTtl;
  els.t_mirrorTtl.textContent = d.mirrorTtl;
  els.t_shiftTtl.textContent = d.shiftTtl;
  els.btn_mv_fv.textContent = d.mvFv; els.btn_mv_fv.title = d.mvFvT;
  els.btn_mv_fh.textContent = d.mvFh; els.btn_mv_fh.title = d.mvFhT;
  els.btn_mv_d1.textContent = d.mvD1; els.btn_mv_d1.title = d.mvD1T;
  els.btn_mv_d2.textContent = d.mvD2; els.btn_mv_d2.title = d.mvD2T;
  els.btn_mv_close.title = d.closeTtl;
  els.btn_shift_close.title = d.closeTtl;
  els.btn_mv_up.title = d.mvUpT; els.btn_mv_down.title = d.mvDownT;
  els.btn_mv_left.title = d.mvLeftT; els.btn_mv_right.title = d.mvRightT;
  els.btn_save.textContent = d.savePos;
  els.btn_review.textContent = d.review;
  if (els.btn_link) els.btn_link.textContent = (S.lang === 'en') ? 'Link' : '连线';
  els.btn_copy.title = d.copy; els.btn_copy.setAttribute('aria-label', d.copy);
  els.btn_paste.title = d.pasteLoad || d.paste;
  els.btn_paste.setAttribute('aria-label', els.btn_paste.title);
  if (els.btn_vis_codecopy) els.btn_vis_codecopy.textContent = d.copy;
  els.btn_recite.textContent = d.recite;
  els.btn_replay.textContent = d.replay;
  els.btn_rv_exit.textContent = d.exit;
  els.btn_redo_rv.textContent = d.redo;
  els.btn_save_rv.textContent = d.savePos;

  syncRvNumBtn();
  if (els.btn_history) els.btn_history.textContent = d.openDrawer;

  if (!RV_MODE) {
    if (els.btn_color) els.btn_color.textContent = d.color;
    if (els.t_color) els.t_color.textContent = d.color;
    els.cp_close.textContent = d.cpClose;
    els.cp_reset.textContent = d.cpReset;
    els.t_cpTarget.textContent = d.cpTarget;
    els.t_cpHex.textContent = d.cpHex;
    els.t_cpPreset.textContent = d.cpPreset;
    if (els.t_cpCustom) els.t_cpCustom.textContent = d.cpCustom;
    if (els.cp_custom) els.cp_custom.textContent = d.cpCustom;
    if (els.cp_custom_back) {
      els.cp_custom_back.title = d.cpBackThemes;
      els.cp_custom_back.setAttribute('aria-label', d.cpBackThemes);
    }
    try { cpPaintThemes(); } catch (eCPT) {}
    var ctt = els.cp_target.querySelectorAll('button');
    if (ctt[0]) ctt[0].textContent = d.cpBoard;
    if (ctt[1]) ctt[1].textContent = d.cpPage;

    if (els.btn_set) els.btn_set.textContent = d.btnSet;
    if (els.btn_settings) { els.btn_settings.textContent = d.setWin; els.btn_settings.title = d.setWin; }
    buildCardMenu();
    if (els.btn_aiside) els.btn_aiside.textContent = d.btnAiside;
    try { syncTrainerNumBtn(); } catch (eNB) {}
    if (els.ai_side_b && els.ai_side_b.querySelector('.tgl-txt')) els.ai_side_b.querySelector('.tgl-txt').textContent = d.aiSideB;
    if (els.ai_side_w && els.ai_side_w.querySelector('.tgl-txt')) els.ai_side_w.querySelector('.tgl-txt').textContent = d.aiSideW;
    if (els.t_aiTurn) els.t_aiTurn.textContent = d.aiTurnLbl;
    [].forEach.call(document.querySelectorAll('.pinkey'), function (pk) {
      var cd = pk.closest('.card');
      pinKeySync(pk, cd ? cd.getAttribute('data-id') : '');
    });
    if (els.btn_live) liveAnaUI();
    els.t_analysis.textContent = d.analysis;
    if (els.t_curveTtl) els.t_curveTtl.textContent = d.curve;
    [].forEach.call(document.querySelectorAll('.ci-score'), function (el) { el.textContent = d.score; });
    [].forEach.call(document.querySelectorAll('.ci-win'), function (el) { el.textContent = d.winRate; });
    drawCurveInfo();
    els.btn_an_defend.textContent = (G.ana.busy && G.ana.kind === 'defend') ? d.anStopScan : d.anDefend;
    balUI();               /* State and labels for the Balance toggle + point-count cycle segmented control */
    balPNLabel();

    if (els.btn_fwd) els.btn_fwd.textContent = d.fwd;
    if (els.btn_fwd_ok) els.btn_fwd_ok.textContent = d.fwdOk;
    if (els.fwdLg) {
      els.fwdLg.title = d.fwdLegend;

      var lgEms = els.fwdLg.querySelectorAll('em');
      if (lgEms[0]) lgEms[0].textContent = d.fwdBlack;
      if (lgEms[1]) lgEms[1].textContent = d.fwdWhite;
    }
    document.body.setAttribute('data-lang', S.lang || 'zh');
    if (els.fwdMsg && !G.fwd.busy && !(G.fwd.line && G.fwd.line.length)) els.fwdMsg.textContent = d.fwdIdle;
    anaCalcUI();
    els.t_nbest.textContent = d.nbest;
    if (els.t_nbestHint) els.t_nbestHint.textContent = d.nbestHint;
    if (els.t_multiPv) els.t_multiPv.textContent = d.multiPv;
    if (els.multiPvHint) els.multiPvHint.textContent = d.multiPvHint;
    if (els.candRangeHint) els.candRangeHint.textContent = d.candRangeHint || '';
    if (els.sel_candRange) els.sel_candRange.title = d.candRangeHint || '';
    if (els.inp_maxDepth) { els.inp_maxDepth.placeholder = d.phNone || ''; els.inp_maxDepth.title = d.phDepth || ''; }
    if (els.inp_maxNodes) { els.inp_maxNodes.placeholder = d.phNone || ''; els.inp_maxNodes.title = d.phNodes || ''; }
    if (els.sel_maxDepth) els.sel_maxDepth.title = d.phDepth || '';
    if (els.sel_maxNodes) els.sel_maxNodes.title = d.phNodes || '';
    if (els.sel_multiPv) {
      var mpSel = Math.max(1, Math.min(8, Math.round(+S.nbest || 1)));
      var mpHtml = [];
      for (var mi = 1; mi <= 8; mi++) {
        mpHtml.push('<option value="' + mi + '"' + (mi === mpSel ? ' selected' : '') + '>' + mi + (d.multiPvUnit || '') + '</option>');
      }
      els.sel_multiPv.innerHTML = mpHtml.join('');
    }
    cpSyncSegs();
    applyCardVis();
    if (!G.ana.busy && !G.ana.rows.length) renderAna(d.anIdle, true);

    renderSysInfo();
    renderHashInfo();
    var hostNow = G.host || {};
    if (els.coresHint) els.coresHint.textContent = T('coresHint')
      .replace('{n}', String(hostNow.cpu | 0))
      .replace('{m}', String(Math.max(1, hostNow.threadsMax | 0)));
    if (els.weightsHint) els.weightsHint.textContent = T('weightsHint');
  }
  els.t_history.textContent = d.history;
  els.t_saved.textContent = d.saved;
  els.dr_save.textContent = d.saveSel;
  els.dr_open.textContent = d.openSel;
  els.dr_exp.textContent = d.drExp;
  els.dr_imp.textContent = d.drImp;
  els.dr_del.textContent = d.delSel;
  els.dr_close.textContent = d.closeDr;

  if (els.dr_all) els.dr_all.textContent = drAllSelected() ? d.selNone : d.selAll;
  els.btn_rv_hist.textContent = d.history;
  document.documentElement.lang = S.lang;
  var mm = els.seg_mode.querySelectorAll('button');

  if (mm[0]) mm[0].textContent = S.lang === 'en' ? 'Play' : '对弈';
  if (mm[1]) mm[1].textContent = S.lang === 'en' ? 'Free' : '摆盘';
  if (mm[2]) mm[2].textContent = S.lang === 'en' ? 'Endgame' : '残局';

  if (els.btn_eg_ok) els.btn_eg_ok.textContent = S.egLocked ? d.egOkOn : d.egOk;
  if (els.btn_eg_seq) els.btn_eg_seq.textContent = d.egSeq;
  if (els.btn_eg_free) els.btn_eg_free.textContent = d.egFree;
  if (els.btn_eg_b) els.btn_eg_b.textContent = d.egB;
  if (els.btn_eg_w) els.btn_eg_w.textContent = d.egW;
  var ss = els.seg_side.querySelectorAll('button');

  if (ss[0]) { var t0 = ss[0].querySelector('.tgl-txt'); if (t0) t0.textContent = d.sideAiB; else ss[0].textContent = d.sideAiB; }
  if (ss[1]) { var t1 = ss[1].querySelector('.tgl-txt'); if (t1) t1.textContent = d.sideAiW; else ss[1].textContent = d.sideAiW; }

  if (els.sideHint) els.sideHint.textContent = aiVsAi()
    ? (S.mode === 'pve' ? d.sideHintBoth : d.sideHintBothPlace)
    : humanBoth() ? d.sideHintNone : (S.aiB ? d.sideHintB : d.sideHintW);

  var rn = I18N[S.lang].ruleName || {};
  [].forEach.call(els.sel_rule.querySelectorAll('option'), function (o) {
    if (rn[o.value]) o.textContent = rn[o.value];
  });
  els.btn_ten.textContent = d.ten;

  if (els.btn_balcall) {
    els.btn_balcall.textContent = d.balCall;
    els.btn_balcall.title = d.balCallT;
  }

  if (els.btn_tara_yes) els.btn_tara_yes.textContent = d.taraYes;
  if (els.btn_tara_no) els.btn_tara_no.textContent = d.taraNo;
  if (els.btn_about) els.btn_about.textContent = T('about');
  if (els.t_about) els.t_about.textContent = T('about');
  if (els.ab_close) els.ab_close.textContent = T('aboutClose');
  renderAbout();

  [].forEach.call(document.querySelectorAll('[data-tip]'), function (e) {
    var k = e.getAttribute('data-tip');
    if (k && d[k]) e.title = d[k];
  });

  if (!RV_MODE && !VIS_MODE) document.title = T('docTitle');

  if (els.btn_vis) els.btn_vis.textContent = d.vis;
  if (els.t_visTtl) els.t_visTtl.textContent = d.visTtl;
  if (els.t_visHint) els.t_visHint.textContent = d.visHint;
  if (els.btn_vis_upload) els.btn_vis_upload.textContent = d.visUpload;
  if (els.btn_vis_shot) els.btn_vis_shot.textContent = d.visShot;

  if (els.btn_vis_crop) els.btn_vis_crop.textContent = d.visCrop;
  if (els.t_visCropTitle) els.t_visCropTitle.textContent = d.visCropTitle;
  if (els.t_visCropHint) els.t_visCropHint.textContent = d.visCropHint;
  if (els.btn_crop_reset) els.btn_crop_reset.textContent = d.visCropReset;
  if (els.btn_crop_cancel) els.btn_crop_cancel.textContent = d.visCropCancel;
  if (els.btn_crop_ok) els.btn_crop_ok.textContent = d.visCropOk;
  if (els.btn_vis_del) els.btn_vis_del.title = d.visDelTitle;

  if (els.t_visDrawer) els.t_visDrawer.textContent = d.visDrawerTtl;
  if (els.t_vdTip) els.t_vdTip.textContent = d.visVdTip;
  if (els.visPos) els.visPos.title = d.visPillTip;
  if (VIS_MODE && els.visInput && document.activeElement !== els.visInput) els.visInput.placeholder = T('visBoxHintCode');
  if (els.btn_vis_rec) els.btn_vis_rec.textContent = d.visRec;
  if (els.btn_vis_rc) els.btn_vis_rc.textContent = d.visRc;
  if (els.btn_vis_rc) els.btn_vis_rc.title = d.visRc;
  if (els.btn_vis_load) els.btn_vis_load.textContent = d.visLoad;

  if (els.btn_vis_edit) els.btn_vis_edit.textContent = d.visEdit;
  if (els.btn_vis_vc) { els.btn_vis_vc.textContent = d.visVc; els.btn_vis_vc.title = d.visVcTip; }
  if (els.btn_ve_swap) els.btn_ve_swap.textContent = d.veSwap;
  if (els.btn_ve_del) els.btn_ve_del.textContent = d.veDel;
  if (els.btn_ve_add) els.btn_ve_add.textContent = d.veAdd;
  if (els.btn_ve_addb) els.btn_ve_addb.textContent = d.veAddB;
  if (els.btn_ve_addw) els.btn_ve_addw.textContent = d.veAddW;
  if (els.btn_ve_undo) els.btn_ve_undo.textContent = d.veUndo;
  if (els.t_vcxPop) els.t_vcxPop.textContent = d.vcxPopTitle;
  if (els.vcxPop_close) els.vcxPop_close.textContent = d.aboutClose;

  if (els.btn_ve_fillb) els.btn_ve_fillb.textContent = d.veFillB;
  if (els.btn_ve_fillw) els.btn_ve_fillw.textContent = d.veFillW;
  if (els.t_visCode) els.t_visCode.textContent = d.visCode;
  if (els.btn_fwd_vcf) els.btn_fwd_vcf.textContent = d.fwdFindVcf;
  if (els.btn_fwd_vct) els.btn_fwd_vct.textContent = d.fwdFindVct;

  if (els.btn_fwd_clear) els.btn_fwd_clear.textContent = d.fwdClear;
  if (els.btn_vd_sel) els.btn_vd_sel.textContent =
    els.btn_vd_sel.classList.contains('accent') ? d.visSelOn : d.visSelOff;
  if (els.btn_vd_all) els.btn_vd_all.textContent = d.visSelAll;
  if (els.btn_vd_del) els.btn_vd_del.textContent = d.visDelSel;
  if (VIS_MODE) document.title = T('visTitle');

  if (HOST) tellHost({ type: 'uiTheme', theme: themeKey(), bg: pageBgHex(), lang: S.lang, cssVars: S.cssVars });
  setLangBtn();
  applyRuleHint();
  renderDrawer();
  drawCurve();
}

function setLangBtn() {
  if (els && els.btn_lang) els.btn_lang.textContent = (S.lang === 'en') ? '中' : 'EN';
}
function applyRuleHint() {
  var h = (I18N[S.lang].ruleHint || {})[+S.rule];
  els.ruleHint.textContent = h || '';
}

function themeKey() { return (S.theme === 'custom') ? (S.customBase === 'dark' ? 'dark' : 'light')
                                                    : (S.theme || 'light'); }
function applyTheme() {
  document.body.setAttribute('data-theme', themeKey());

  applyColors();
  paint();
  drawCurve();
  if (els.btn_color) els.btn_color.title = T('color');
  cpSyncSegs();
  // the colour chip in the settings window follows the theme
  try { syncSetKeys(); } catch (eSK) {}

  if (HOST) tellHost({ type: 'uiTheme', theme: themeKey(), bg: pageBgHex(), lang: S.lang, cssVars: S.cssVars });
}
window.GB_onHost = function (m) {
  if (!m) return;
  try {
    G.host = G.host || {};
    G.host.threadsMax = m.threadsMax | 0;
    G.host.threadsDefault = m.threadsDefault | 0;
    G.host.cpu = m.cpu | 0;
    G.host.physCores = m.physCores | 0;
    G.host.userThreads = m.userThreads | 0;
    G.host.userHashMB = m.userHashMB | 0;
    if (typeof m.avx2 === 'boolean') {
      G.host.sse = !!m.sse; G.host.avx2 = !!m.avx2; G.host.avx512 = !!m.avx512;
      G.host.avx512vnni = !!m.avx512vnni; G.host.avxvnni = !!m.avxvnni;
      G.host.variant = m.variant || '';
      G.host.variantBench = m.variantBench || '';
      try { fillVariantSelect(); } catch (eV) {}
    }
  } catch (e0) {}
  var maxT = m.threadsMax | 0;
  if (!(maxT >= 1)) return;
  if (m.userThreads >= MIN_THREADS) S.cores = m.userThreads;
  if (!(S.cores >= 10 && S.cores <= 12 && maxT > S.cores)) return;
  if (migFlag('threadsTopo3')) return;
  var _old = S.cores;
  S.cores = maxT;
  try { enginePrefSet(S.cores, S.hashMB); } catch (e1) {}
  try { save(); } catch (e2) {}
  try { applyEngineConfig(); } catch (e3) {}
  try { console.log('[threads] topo migrate ' + _old + ' -> ' + maxT); } catch (e4) {}
};

function variantCapsNorm(x) {
  x = x || {};
  return {
    hasSSE:        !!(x.hasSSE        !== undefined ? x.hasSSE        : x.sse),
    hasAVX2:       !!(x.hasAVX2       !== undefined ? x.hasAVX2       : x.avx2),
    hasAVX512:     !!(x.hasAVX512     !== undefined ? x.hasAVX512     : x.avx512),
    hasAVX512VNNI: !!(x.hasAVX512VNNI !== undefined ? x.hasAVX512VNNI : x.avx512vnni),
    hasAVXVNNI:    !!(x.hasAVXVNNI    !== undefined ? x.hasAVXVNNI    : x.avxvnni)
  };
}
function fillVariantSelect() {
  var el = els.sel_variant;
  if (!el) return;
  var cur = variantPrefGet();
  S.variant = cur;
  var vHint = function (val) {
    var h = els.variantHint;
    if (!h) return;
    var txt;
    if (!val) {
      txt = T('vHintAuto');
      var b = (G.host || {}).variantBench || (G.sysInfo || {}).variantBench;
      if (b) txt += ' · ' + T('vHintBench').replace('{v}', b);
    } else {
      txt = T('vHint' + (val === 'avx512vnni' ? '512vnni' :
                         val === 'avx512' ? '512' :
                         val === 'avxvnni' ? 'Vnni' :
                         val === 'avx2' ? '2' : 'Sse'));
    }
    if (h.textContent !== txt) h.textContent = txt;
  };
  vHint(cur);
  var mk = function (c) {
    c = variantCapsNorm(c);
    var list = [];
    if (c.hasAVX512VNNI) list.push(['avx512vnni', 'AVX-512 VNNI', 'vHint512vnni']);
    if (c.hasAVX512)     list.push(['avx512', 'AVX-512', 'vHint512']);
    if (c.hasAVXVNNI)    list.push(['avxvnni', 'AVX-VNNI', 'vHintVnni']);
    if (c.hasAVX2)       list.push(['avx2', 'AVX2', 'vHint2']);
    if (c.hasSSE)        list.push(['sse', 'SSE', 'vHintSse']);
    var html = '<option value=""' + (cur ? '' : ' selected') + ' title="' + escHtml(T('vHintAuto')) + '">' + T('vAuto') + '</option>' +
      list.map(function (o) {
        return '<option value="' + o[0] + '"' + (o[0] === cur ? ' selected' : '') +
               ' title="' + escHtml(T(o[2])) + '">' + o[1] + '</option>';
      }).join('');
    if (el.innerHTML !== html) el.innerHTML = html;
  };
  var html0 = '<option value=""' + (cur ? '' : ' selected') + '>' + T('vAuto') + '</option>';
  if (el.innerHTML !== html0) el.innerHTML = html0;

  var h = G.host || {};
  if (typeof h.avx2 === 'boolean' || typeof h.hasAVX2 === 'boolean') { mk(h); return; }
  if (G.capsCache2) { mk(G.capsCache2); return; }
  try {
    LocalAI.caps().then(function (c) {
      c = c || {};
      if (!c.hasSSE) return;
      G.capsCache2 = { hasSSE: c.hasSSE, hasAVX2: c.hasAVX2, hasAVX512: c.hasAVX512,
                       hasAVX512VNNI: c.hasAVX512VNNI, hasAVXVNNI: c.hasAVXVNNI };
      mk(G.capsCache2);
    });
  } catch (e) {}
}

function selSyncCustom(el, v, fmt) {
  if (!el) return;
  var has = false;
  [].forEach.call(el.options, function (o) { if (+o.value === v) has = true; });
  if (!has) {
    var o = document.createElement('option');
    o.value = String(v);
    o.textContent = fmt(v);
    el.appendChild(o);
  }
  el.value = String(v);
}

function applyEngineConfig() {
  // Send threads/hash from the dedicated engine key (S may have been polluted by another
  // window's save). This is the single gate that keeps the link window and the main UI in
  // sync with the engine: whatever window triggers it, the host gets the user's real choice.
  var eo = enginePrefGet();
  if (eo.cores >= MIN_THREADS) S.cores = eo.cores;
  if (eo.hashMB >= 1) S.hashMB = eo.hashMB;
  if (!S.weights) S.weights = weightsPrefGet();
  var wMode = (S.weights === 'classic' || S.weights === 'nnue') ? S.weights : defaultWeightsMode();
  if (!S.variant) S.variant = variantPrefGet();
  var extra = { caution: (S.candRange >= 0 && S.candRange <= 5) ? S.candRange : 3,
                maxDepth: S.maxDepth || 0, maxNodes: S.maxNodes || 0,
                variant: S.variant || '' };
  LocalAI.config(S.cores, S.hashMB, wMode, extra);

  tellHost({ type: 'engineConfig', threads: S.cores || 0, hashMB: S.hashMB || 0, weights: wMode,
             caution: extra.caution, maxDepth: extra.maxDepth, maxNodes: extra.maxNodes,
             variant: extra.variant });
}

function defaultWeightsMode() {
  var h = G.host || {};
  if (h.hasAVX2 === false || h.avx2 === false) return 'classic';
  return 'nnue';
}

function hexToRgb255(hex) {
  var s = String(hex == null ? '' : hex).trim();
  var m = /^#?([0-9a-f]{6})$/i.exec(s);
  if (m) { var v = parseInt(m[1], 16); return [(v >> 16) & 255, (v >> 8) & 255, v & 255]; }

  var m3 = /rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)/i.exec(s);
  return m3 ? [+m3[1], +m3[2], +m3[3]] : null;
}
function rgbToHex(r, g, b) {
  function h(n) { n = Math.max(0, Math.min(255, Math.round(n))); return ('0' + n.toString(16)).slice(-2); }
  return '#' + h(r) + h(g) + h(b);
}
function mixHex(hex, other, t) {
  var a = hexToRgb255(hex), b = hexToRgb255(other);
  if (!a || !b) return hex;
  return rgbToHex(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t);
}

function rgbToHsv(r, g, b) {
  r /= 255; g /= 255; b /= 255;
  var mx = Math.max(r, g, b), mn = Math.min(r, g, b), d = mx - mn, h = -1;
  if (d > 1e-6) {
    if (mx === r) h = ((g - b) / d) % 6;
    else if (mx === g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h *= 60; if (h < 0) h += 360;
  }
  return { h: h, s: mx ? d / mx : 0, v: mx };
}
function hsvToRgb(h, s, v) {
  h = ((h % 360) + 360) % 360;
  var c = v * s, x = c * (1 - Math.abs(((h / 60) % 2) - 1)), m = v - c;
  var t = (h < 60) ? [c, x, 0] : (h < 120) ? [x, c, 0] : (h < 180) ? [0, c, x]
        : (h < 240) ? [0, x, c] : (h < 300) ? [x, 0, c] : [c, 0, x];
  return [(t[0] + m) * 255, (t[1] + m) * 255, (t[2] + m) * 255];
}
function lum255(rgb) { return (0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]) / 255; }

function boardVarsFrom(hex) {
  var rgb = hexToRgb255(hex);
  if (!rgb) return null;
  var hsv = rgbToHsv(rgb[0], rgb[1], rgb[2]);
  var f = (hsv.v < 0.55) ? 1 : -1;
  function shade(dv, ds) {
    return rgbToHex.apply(null, hsvToRgb(hsv.h, Math.max(0.08, Math.min(0.92, hsv.s + ds)),
                                        Math.max(0.08, Math.min(0.98, hsv.v + f * dv))));
  }
  return {
    '--board': rgbToHex(rgb[0], rgb[1], rgb[2]),
    '--line': shade(0.20, 0.06),
    '--star': shade(0.34, 0.08),
    '--axis': shade(0.28, 0.06),
  };
}

function pageVarsFrom(hex) {
  var rgb = hexToRgb255(hex);
  if (!rgb) return null;
  var base = rgbToHex(rgb[0], rgb[1], rgb[2]);
  if (lum255(rgb) < 0.5) {
    return {
      '--bg': base, '--card': mixHex(base, '#ffffff', 0.07), '--chip': mixHex(base, '#ffffff', 0.13),
      '--border': mixHex(base, '#ffffff', 0.22), '--ink': '#e7e9ec', '--sub': '#9aa0a6',
      '--chip-on': '#e7e9ec', '--chip-on-ink': mixHex(base, '#000000', 0.3),
    };
  }
  return {
    '--bg': base, '--card': mixHex(base, '#ffffff', 0.55), '--chip': mixHex(base, '#ffffff', 0.3),
    '--border': mixHex(base, '#000000', 0.12), '--ink': '#191919', '--sub': '#8a8a86',
    '--chip-on': '#191919', '--chip-on-ink': '#ffffff',
  };
}

var COLOR_VARS = ['--board', '--line', '--star', '--axis',
                  '--bg', '--card', '--chip', '--border', '--ink', '--sub',
                  '--chip-on', '--chip-on-ink', '--accent', '--accent-ink'];

function computeColorVars() {
  var vars = {}, k;
  var b = boardVarsFrom(S.boardColor); if (b) for (k in b) vars[k] = b[k];
  var p = pageVarsFrom(S.pageBgColor); if (p) for (k in p) vars[k] = p[k];
  // a preset interface theme also carries its own muted accent (buttons / selected tabs)
  var a = (S.customColors && typeof S.customColors === 'object') ? hexToRgb255(S.customColors.accent) : null;
  if (a) {
    vars['--accent'] = rgbToHex(a[0], a[1], a[2]);
    vars['--accent-ink'] = (lum255(a) > 0.62) ? '#1b1b1b' : '#ffffff';
  }
  S.cssVars = Object.keys(vars).length ? vars : null;
  return S.cssVars;
}

function applyColorVars(vars) {
  COLOR_VARS.forEach(function (n) { document.body.style.removeProperty(n); });
  if (vars) for (var k in vars) document.body.style.setProperty(k, vars[k]);
}
// 2026-10-31 (user): sky-blue option labels, but never blue-on-blue.
function _colRGB(str) {
  if (!str) return null;
  var t = String(str).trim();
  var m = /rgba?\(\s*([\d.]+)[,\s]+([\d.]+)[,\s]+([\d.]+)(?:[,\s\/]+([\d.]+))?\s*\)/i.exec(t);
  if (m) return [+m[1], +m[2], +m[3], m[4] === undefined ? 1 : +m[4]];
  m = /^#([0-9a-f]{6})$/i.exec(t);
  if (m) { var n = parseInt(m[1], 16); return [(n >> 16) & 255, (n >> 8) & 255, n & 255, 1]; }
  m = /^#([0-9a-f]{3})$/i.exec(t);
  if (m) return [parseInt(m[1][0] + m[1][0], 16), parseInt(m[1][1] + m[1][1], 16), parseInt(m[1][2] + m[1][2], 16), 1];
  return null;
}
function _relLum(c) {
  function f(v) { v /= 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }
  return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]);
}
function _contrastRatio(a, b) {
  var la = _relLum(a), lb = _relLum(b), hi = Math.max(la, lb), lo = Math.min(la, lb);
  return (hi + 0.05) / (lo + 0.05);
}
function _rgb2hsl(c) {
  var r = c[0] / 255, g = c[1] / 255, b = c[2] / 255;
  var mx = Math.max(r, g, b), mn = Math.min(r, g, b), d = mx - mn, h = 0, sat = 0, l = (mx + mn) / 2;
  if (d > 0) {
    sat = l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
    if (mx === r) h = (g - b) / d + (g < b ? 6 : 0);
    else if (mx === g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h *= 60;
  }
  return { h: h, s: sat, l: l };
}
function syncLabelAccent() {
  var dark = document.body.getAttribute('data-theme') === 'dark';
  var sky = dark ? [0x5c, 0xb8, 0xf2] : [0x2f, 0x9a, 0xe0];
  var bg = _colRGB(getComputedStyle(document.body).backgroundColor);
  if (!bg || bg[3] < 0.5) bg = _colRGB(getComputedStyle(document.body).getPropertyValue('--bg'));
  if (!bg || bg[3] < 0.5) bg = dark ? [38, 39, 42] : [246, 246, 244];
  // Blue labels only fail on a background that is itself blue: judge by hue, not by the WCAG
  // ratio - sky blue on a neutral light page is only ~2.8:1 yet still perfectly readable.
  var hsl = _rgb2hsl(bg);
  var blueish = hsl.h >= 170 && hsl.h <= 235 && hsl.s > 0.10;
  var tooClose = _contrastRatio(sky, bg) < 1.9;
  var ink = sky;
  if (blueish || tooClose) ink = (hsl.l > 0.52) ? [22, 24, 28] : [255, 255, 255];
  document.body.style.setProperty('--lbl-accent', 'rgb(' + ink[0] + ',' + ink[1] + ',' + ink[2] + ')');
}
function applyColors() { applyColorVars(computeColorVars()); try { syncLabelAccent(); } catch (eLA) {} }

var CP = { h: 40, s: 0.45, v: 0.85, target: 'board', drag: 0 };

var CP_PRESETS = ['#d9b878', '#e3be6f', '#ecdcbb', '#c3cbb4', '#a5804e'];

// Theme page fully rewritten (user request):
// 20 themes = 2 regular (light / dark) + 18 colour sets, all low-saturation, low-contrast
// 'minimal / premium / plain' palettes; each theme = page background + board background + one understated accent colour.
// The 18 colour sets keep the old 12 (5 light ones got softer page backgrounds, smoke grey -> blue grey),
// add 4 blue / grey sets (stone blue / night blue / silver grey / graphite) and 2 multicolour (morning glow / aurora);
// hue, lightness and warm/cool are spread apart so all 18 are distinguishable at a glance.
// 36 themes = 2 regular (light / dark) + 34 colour families. Every theme is a calm,
// low-saturation palette: a page tone (the theme is mostly the page), a board tone that
// stones read on without glare, and one quiet accent. `prev` keeps the palette shipped
// before the softening pass so an existing selection can migrate instead of dropping to
// "custom". Light / dark keep the classic wood board.
var CP_THEMES = [
  { id: 'light', kind: 'light', page: '#f6f6f4', board: '#d9b878', accent: '#2f86d6', prev: { page: '#f6f6f4', board: '#d9b878', accent: '#2f86d6' } },
  { id: 'dark', kind: 'dark', page: '#26272a', board: '#d9b878', accent: '#2e6da4', prev: { page: '#26272a', board: '#d9b878', accent: '#2e6da4' } },
  { id: 'paper', base: 'light', page: '#f7f6f2', board: '#d2c5b3', accent: '#86694a', prev: { page: '#f5f2ec', board: '#d8c3a5', accent: '#86694a' } },
  { id: 'celadon', base: 'light', page: '#f2f5f3', board: '#c4d0c7', accent: '#5a7c68', prev: { page: '#ecf2ee', board: '#bcd1c2', accent: '#5a7c68' } },
  { id: 'mist', base: 'light', page: '#f3f6f9', board: '#c1ced8', accent: '#4f7592', prev: { page: '#ecf2f7', board: '#b6cbdd', accent: '#4f7592' } },
  { id: 'bluegray', base: 'light', page: '#f0f2f4', board: '#b2bbc2', accent: '#465c6b', prev: { page: '#e9edf0', board: '#a8b7c3', accent: '#465c6b' } },
  { id: 'dune', base: 'light', page: '#f6f0e7', board: '#beab91', accent: '#795a34', prev: { page: '#f5ead9', board: '#c8a87c', accent: '#795a34' } },
  { id: 'tundra', base: 'light', page: '#f3f5ee', board: '#b6bead', accent: '#596b4c', prev: { page: '#eef2e6', board: '#b2bfa3', accent: '#596b4c' } },
  { id: 'dusk', base: 'dark', page: '#2d343d', board: '#6c7782', accent: '#aec4d8', prev: { page: '#222932', board: '#5e6d7c', accent: '#aec4d8' } },
  { id: 'walnut', base: 'dark', page: '#312c2b', board: '#807061', accent: '#c9ab87', prev: { page: '#262120', board: '#7a6551', accent: '#c9ab87' } },
  { id: 'pine', base: 'dark', page: '#293432', board: '#617e77', accent: '#9cc3b5', prev: { page: '#1e2927', board: '#52786f', accent: '#9cc3b5' } },
  { id: 'wine', base: 'dark', page: '#352c2f', board: '#7f6569', accent: '#cda3a8', prev: { page: '#2a2124', board: '#79565b', accent: '#cda3a8' } },
  { id: 'ink', base: 'dark', page: '#24272d', board: '#545e6c', accent: '#9db1c8', prev: { page: '#191c21', board: '#445164', accent: '#9db1c8' } },
  { id: 'mauve', base: 'dark', page: '#2f2a36', board: '#746980', accent: '#c1afd5', prev: { page: '#241f2b', board: '#6a5b79', accent: '#c1afd5' } },
  { id: 'slate', base: 'light', page: '#eff3f4', board: '#9cb0b5', accent: '#336168', prev: { page: '#e7eff0', board: '#8fb0b7', accent: '#336168' } },
  { id: 'navy', base: 'dark', page: '#252d3b', board: '#515d70', accent: '#94aed1', prev: { page: '#1a2230', board: '#415069', accent: '#94aed1' } },
  { id: 'silver', base: 'light', page: '#f5f5f4', board: '#c7c8c7', accent: '#5c6265', prev: { page: '#f1f1ef', board: '#c3c5c3', accent: '#5c6265' } },
  { id: 'graphite', base: 'dark', page: '#2b2c2e', board: '#66686b', accent: '#a8aeb3', prev: { page: '#202123', board: '#5a5d60', accent: '#a8aeb3' } },
  { id: 'dawn', base: 'light', page: '#f9f4f3', board: '#cbbbbf', accent: '#a26770', prev: { page: '#f7efed', board: '#cdb2b9', accent: '#a26770' } },
  { id: 'aurora', base: 'dark', page: '#263034', board: '#5d8083', accent: '#d6ab6c', prev: { page: '#1b2529', board: '#4c7a7e', accent: '#d6ab6c' } },
  { id: 'latte', base: 'light', page: '#f6f3f0', board: '#c8bdb1', accent: '#7a5c3e' },
  { id: 'bamboo', base: 'light', page: '#f1f5f2', board: '#b4c5b6', accent: '#4f6b4a' },
  { id: 'lotus', base: 'light', page: '#f5f1f3', board: '#c4b5bc', accent: '#8c5f72' },
  { id: 'lavender', base: 'light', page: '#f3f1f5', board: '#bbb4c5', accent: '#6b5f8a' },
  { id: 'apricot', base: 'light', page: '#f7f3f0', board: '#cabbb0', accent: '#8a6136' },
  { id: 'jade', base: 'light', page: '#f1f5f5', board: '#b4c5c2', accent: '#3f6f63' },
  { id: 'clay', base: 'light', page: '#f6f2f1', board: '#c6b9b3', accent: '#7d5a44' },
  { id: 'fog', base: 'light', page: '#f2f3f4', board: '#babdc0', accent: '#5a6268' },
  { id: 'glacier', base: 'light', page: '#f1f4f6', board: '#b3c0c7', accent: '#3c627a' },
  { id: 'wheat', base: 'light', page: '#f6f5f0', board: '#c8c2b1', accent: '#7a6329' },
  { id: 'plum', base: 'dark', page: '#2a2126', board: '#6c5b66', accent: '#c6aab8' },
  { id: 'forest', base: 'dark', page: '#202a24', board: '#5a6d60', accent: '#a6bfa9' },
  { id: 'indigo', base: 'dark', page: '#1e202c', board: '#575a70', accent: '#9fadd2' },
  { id: 'cocoa', base: 'dark', page: '#2b2420', board: '#6e6159', accent: '#c4a98c' },
  { id: 'rosewood', base: 'dark', page: '#2c211e', board: '#705c57', accent: '#cda396' },
  { id: 'ocean', base: 'dark', page: '#1c2a2f', board: '#526c75', accent: '#96bccd' },
];

function cpNormHex(h) {
  var rgb = hexToRgb255(h);
  return rgb ? rgbToHex(rgb[0], rgb[1], rgb[2]).toLowerCase() : '';
}
function cpThemeById(id) {
  for (var i = 0; i < CP_THEMES.length; i++) if (CP_THEMES[i].id === id) return CP_THEMES[i];
  return null;
}
// A preset stays highlighted even after its palette is softened: the chosen id lives in
// S.themePreset, and hand edits clear it so a bespoke palette highlights "custom" instead.
function cpActiveTheme() {
  if (S.theme === 'light' || S.theme === 'dark') return S.theme;
  if (S.theme !== 'custom') return '';
  var b = cpNormHex(S.boardColor), p = cpNormHex(S.pageBgColor);
  var acc = cpNormHex(S.customColors && S.customColors.accent);
  if (!acc) return '';
  var pin = S.themePreset && cpThemeById(S.themePreset);
  if (pin && b === cpNormHex(pin.board) && p === cpNormHex(pin.page) && acc === cpNormHex(pin.accent)) return pin.id;
  if (pin) return '';
  for (var i = 0; i < CP_THEMES.length; i++) {
    var t = CP_THEMES[i];
    if (t.kind === 'light' || t.kind === 'dark') continue;
    if (b === cpNormHex(t.board) && p === cpNormHex(t.page) && acc === cpNormHex(t.accent)) return t.id;
  }
  return '';
}
// One-shot migration: a palette saved under an older, harsher revision of the same theme
// is moved to the softened values so the user keeps the theme they picked.
function cpMigrateThemes() {
  if (S.theme !== 'custom' || !S.customColors) return false;
  var b = cpNormHex(S.boardColor), p = cpNormHex(S.pageBgColor), acc = cpNormHex(S.customColors.accent);
  if (!b || !p || !acc) return false;
  for (var i = 0; i < CP_THEMES.length; i++) {
    var t = CP_THEMES[i], o = t.prev;
    if (!o) continue;
    if (b === cpNormHex(o.board) && p === cpNormHex(o.page) && acc === cpNormHex(o.accent)) {
      cpApplyTheme(t);
      return true;
    }
  }
  return false;
}
function cpThemeName(t) {
  return T('cpTh' + t.id.charAt(0).toUpperCase() + t.id.slice(1));
}
function cpPaintThemes() {
  var box = els.cp_theme_presets;
  if (!box) return;
  box.innerHTML = CP_THEMES.map(function (t) {
    var nm = cpThemeName(t);
    return '<button type="button" data-thm="' + t.id + '" title="' + nm + '">' +
      '<span class="cp-th-sw" style="background:' + t.page + '">' +
        '<i style="background:' + t.board + '"></i>' +
        '<b style="background:' + t.accent + '"></b>' +
      '</span>' +
      '<span class="cp-th-nm">' + nm + '</span>' +
    '</button>';
  }).join('');
  [].forEach.call(box.querySelectorAll('button'), function (b) {
    b.onclick = function () {
      var t = cpThemeById(b.getAttribute('data-thm'));
      if (t) cpApplyTheme(t);
    };
  });
  cpSyncThemes();
}
function cpSyncThemes() {
  var box = els.cp_theme_presets;
  if (!box) return;
  var active = cpActiveTheme();
  [].forEach.call(box.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-thm') === active);
  });
  // a hand-made palette (or custom colours that match no preset) highlights the custom key
  if (els.cp_custom) els.cp_custom.classList.toggle('on', S.theme === 'custom' && !active);
}
function cpApplyTheme(t) {
  if (!t) return;
  S.themePreset = t.id;
  if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
  if (t.kind === 'light' || t.kind === 'dark') {
    // the two regular themes use the built-in palette, so drop every custom colour
    S.theme = t.kind;
    S.customBase = t.kind;
    S.boardColor = '';
    S.pageBgColor = '';
    S.customColors.board = '';
    S.customColors.page = '';
    S.customColors.accent = '';
    applyColors();
    save();
    applyTheme();
    cpFromColor(cpCurrentHex());
    return;
  }
  S.theme = 'custom';
  S.customBase = t.base;
  S.boardColor = t.board;
  S.pageBgColor = t.page;
  S.customColors.board = t.board;
  S.customColors.page = t.page;
  S.customColors.accent = t.accent;
  applyColors();
  save();
  applyTheme();
  cpFromColor(cpCurrentHex());
}

function cpRGB() { var c = hsvToRgb(CP.h, CP.s, CP.v); return [Math.round(c[0]), Math.round(c[1]), Math.round(c[2])]; }
function cpCurrentHex() {
  var fallback = (CP.target === 'page') ? css('--bg') : css('--board');
  var pick = (CP.target === 'page') ? S.pageBgColor : S.boardColor;
  return hexToRgb255(pick) ? pick : (hexToRgb255(fallback) ? fallback : '#d9b878');
}

function cpRender() {
  var sv = els.cp_sv, hue = els.cp_hue;
  if (!sv || !hue) return;
  var dpr = Math.max(1, Math.min(3, window.devicePixelRatio || 1));
  var W = Math.round(sv.clientWidth || 288), H = Math.round(sv.clientHeight || 150);
  var HW = Math.round(hue.clientWidth || W), HH = Math.round(hue.clientHeight || 16);
  if (W < 16) W = 288; if (H < 16) H = 150;
  if (HW < 16) HW = W; if (HH < 6) HH = 16;
  [[sv, W, H], [hue, HW, HH]].forEach(function (t) {
    var bw = Math.round(t[1] * dpr), bh = Math.round(t[2] * dpr);
    if (t[0].width !== bw || t[0].height !== bh) { t[0].width = bw; t[0].height = bh; }
  });
  var sc = sv.getContext('2d'), hc = hue.getContext('2d');
  sc.setTransform(dpr, 0, 0, dpr, 0, 0); hc.setTransform(dpr, 0, 0, dpr, 0, 0);

  var base = hsvToRgb(CP.h, 1, 1);
  var g = sc.createLinearGradient(0, 0, W, 0);
  g.addColorStop(0, '#ffffff'); g.addColorStop(1, rgbToHex(base[0], base[1], base[2]));
  sc.fillStyle = g; sc.fillRect(0, 0, W, H);
  var g2 = sc.createLinearGradient(0, 0, 0, H);
  g2.addColorStop(0, 'rgba(0,0,0,0)'); g2.addColorStop(1, 'rgba(0,0,0,1)');
  sc.fillStyle = g2; sc.fillRect(0, 0, W, H);

  var cx = CP.s * W, cy = (1 - CP.v) * H;
  sc.lineJoin = 'round';
  sc.lineWidth = 1.6; sc.strokeStyle = 'rgba(0,0,0,.55)';
  sc.beginPath(); sc.arc(cx, cy, 6.7, 0, Math.PI * 2); sc.stroke();
  sc.lineWidth = 2.2; sc.strokeStyle = 'rgba(255,255,255,.98)';
  sc.beginPath(); sc.arc(cx, cy, 5.3, 0, Math.PI * 2); sc.stroke();

  var hg = hc.createLinearGradient(0, 0, HW, 0);
  var steps = Math.max(24, Math.min(360, Math.round(HW * dpr)));
  for (var i = 0; i <= steps; i++) {
    var c = hsvToRgb((i / steps) * 360, 1, 1);
    hg.addColorStop(i / steps, rgbToHex(c[0], c[1], c[2]));
  }
  hc.fillStyle = hg; hc.fillRect(0, 0, HW, HH);

  var hx = Math.max(1.5, Math.min(HW - 1.5, (CP.h / 360) * HW));
  hc.fillStyle = 'rgba(255,255,255,.98)'; hc.fillRect(hx - 1.5, 0, 3, HH);
  hc.lineWidth = 1; hc.strokeStyle = 'rgba(0,0,0,.45)'; hc.strokeRect(hx - 1.5, 0.5, 3, HH - 1);
  cpSyncFields();
}
function cpSyncFields() {
  var rgb = cpRGB(), hex = rgbToHex(rgb[0], rgb[1], rgb[2]);
  if (els.cp_r) els.cp_r.value = rgb[0];
  if (els.cp_g) els.cp_g.value = rgb[1];
  if (els.cp_b) els.cp_b.value = rgb[2];
  els.cp_rn.value = rgb[0]; els.cp_gn.value = rgb[1]; els.cp_bn.value = rgb[2];
  if (document.activeElement !== els.cp_hex) els.cp_hex.value = hex;
  els.cp_prev.style.background = hex;
  [].forEach.call(els.cp_presets.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-c') === hex);
  });
}

function cpLive() {

  if (S.theme !== 'custom') { S.customBase = (S.theme === 'dark') ? 'dark' : 'light'; S.theme = 'custom'; cpSyncSegs(); }

  cpRender();
  var hex = rgbToHex.apply(null, cpRGB());
  if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
  if (CP.target === 'page') { S.pageBgColor = hex; S.customColors.page = hex; }
  else { S.boardColor = hex; S.customColors.board = hex; }
  applyColors(); paint();
  cpSyncThemes();
}

function cpCommit(keepTheme) {
  S.themePreset = '';     // a hand edit is no longer a preset
  if (!keepTheme && S.theme !== 'custom') { S.customBase = (S.theme === 'dark') ? 'dark' : 'light'; S.theme = 'custom'; cpSyncSegs(); }
  var hex = rgbToHex.apply(null, cpRGB());
  if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
  if (CP.target === 'page') { S.pageBgColor = hex; S.customColors.page = hex; }
  else { S.boardColor = hex; S.customColors.board = hex; }

  applyColors();
  save();
  applyTheme();
}
function cpSyncSegs() {
  cpSyncThemes();
  if (els.cpPresetRow) els.cpPresetRow.hidden = (CP.target === 'page');
  if (els.cp_target) [].forEach.call(els.cp_target.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tg') === CP.target);
  });
  if (els.cp_hint) els.cp_hint.textContent = (CP.target === 'page') ? T('cpHintP') : T('cpHintB');
}
function cpFromColor(hex) {
  var rgb = hexToRgb255(hex);
  if (!rgb) return false;
  var hsv = rgbToHsv(rgb[0], rgb[1], rgb[2]);
  if (hsv.h >= 0) CP.h = hsv.h;
  CP.s = hsv.s; CP.v = hsv.v;
  cpRender();
  return true;
}
function cpFromRGB(r, g, b) {
  var hsv = rgbToHsv(Math.max(0, Math.min(255, +r || 0)),
                     Math.max(0, Math.min(255, +g || 0)),
                     Math.max(0, Math.min(255, +b || 0)));
  if (hsv.h >= 0) CP.h = hsv.h;
  CP.s = hsv.s; CP.v = hsv.v;
  cpRender();
}

function cpBindDrag(cv, name, onPos) {
  if (!cv) return;
  function at(e) {
    var r = cv.getBoundingClientRect();
    onPos(Math.max(0, Math.min(1, (e.clientX - r.left) / Math.max(1, r.width))),
          Math.max(0, Math.min(1, (e.clientY - r.top) / Math.max(1, r.height))));
  }
  cv.addEventListener('mousedown', function (e) { CP.drag = name; at(e); e.preventDefault(); });
  window.addEventListener('mousemove', function (e) { if (CP.drag === name) at(e); });
  window.addEventListener('mouseup', function () { if (CP.drag === name) { CP.drag = 0; cpCommit(); } });
}
// the theme page and the palette are two views of the same card: the palette only appears
// after pressing Custom, with the back key returning to the 20 themes
function cpShowCustom(on) {
  on = !!on;
  if (els.cpThemesView) els.cpThemesView.hidden = on;
  if (els.cpCustomView) els.cpCustomView.hidden = !on;
  // settings page: the custom key lives in the header, so it hides while the palette is open,
  // and the page title itself switches to Custom / Theme (no second header row).
  if (els.cp_custom && els.cp_custom.classList.contains('sp-cust-key')) {
    els.cp_custom.hidden = on;
    document.body.classList.toggle('sp-custing', on);
    var ttl = document.getElementById('t_spColorTtl');
    if (ttl) ttl.textContent = on ? T('cpCustom') : T('color');
  }
  if (on) {
    cpSyncSegs();
    cpFromColor(cpCurrentHex());   // also repaints the picker now that it has a real size
  }
}
function openColorPop() {
  if (els.colorPop) els.colorPop.hidden = false;
  cpShowCustom(false);
  cpSyncSegs();
  cpFromColor(cpCurrentHex());
}
function closeColorPop() { if (els.colorPop) els.colorPop.hidden = true; }
// ---- palette window: board colours, page background, themes ----
function wireColors() {
  if (els.btn_color) els.btn_color.onclick = function () { openColorPop(); };
  els.cp_close.onclick = closeColorPop;
  els.colorPop.addEventListener('click', function (e) { if (e.target === els.colorPop) closeColorPop(); });
  if (els.cp_custom) els.cp_custom.onclick = function () { cpShowCustom(true); };
  if (els.cp_custom_back) els.cp_custom_back.onclick = function () { cpShowCustom(false); };
  els.cp_target.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    CP.target = (b.getAttribute('data-tg') === 'page') ? 'page' : 'board';
    cpSyncSegs();
    cpFromColor(cpCurrentHex());
  };

  els.cp_presets.innerHTML = CP_PRESETS.map(function (c) {
    return '<button type="button" data-c="' + c + '" style="background:' + c + '" title="' + c + '"></button>';
  }).join('');
  [].forEach.call(els.cp_presets.querySelectorAll('button'), function (b) {

    b.onclick = function () { cpFromColor(b.getAttribute('data-c')); cpCommit(true); };
  });
  try { cpMigrateThemes(); } catch (eMig) {}
  cpPaintThemes();
  cpBindDrag(els.cp_sv, 'sv', function (x, y) {
    CP.s = x; CP.v = 1 - y; cpLive();
  });
  cpBindDrag(els.cp_hue, 'hue', function (x) {
    CP.h = x * 360; cpLive();
  });

  [['cp_r', 'cp_rn', 0], ['cp_g', 'cp_gn', 1], ['cp_b', 'cp_bn', 2]].forEach(function (t) {
    var s = els[t[0]], n = els[t[1]], idx = t[2];
    function set(v, commit) {
      var rgb = cpRGB(); rgb[idx] = Math.max(0, Math.min(255, Math.round(+v || 0)));
      cpFromRGB(rgb[0], rgb[1], rgb[2]);
      if (commit) cpCommit(); else cpLive();
    }
    if (s) {
      s.oninput = function () { set(s.value, false); };
      s.onchange = function () { set(s.value, true); };
    }
    if (n) n.onchange = function () { set(n.value, true); };
  });
  els.cp_hex.onchange = function () {
    var rgb = hexToRgb255(els.cp_hex.value);
    if (!rgb) { toast(T('cpBad')); cpSyncFields(); return; }
    cpFromRGB(rgb[0], rgb[1], rgb[2]);
    cpCommit();
  };
  els.cp_reset.onclick = function () {
    if (!S.customColors || typeof S.customColors !== 'object') S.customColors = {};
    S.boardColor = ''; S.pageBgColor = '';

    S.customColors.board = ''; S.customColors.page = ''; S.customColors.accent = '';

    if (S.theme === 'custom') { S.theme = 'light'; S.customBase = 'light'; }

    applyColors();
    save();
    applyTheme();
    cpFromColor(cpCurrentHex());
    toast(T('cpReset'));
  };
}

var CARD_IDS = ['setup', 'analysis', 'engine'];
var DEFAULT_CARDS = { setup: 0, analysis: 0, engine: 1 };

var MIN_THREADS = 2;
var PREFS_KEY = 'gbcalc.prefs.v1';
// cores / hashMB are not in this table: the four pages (main / link / replay / vision) each
// own an S over one localStorage, so a stale window's save() overwrote them. They live in
// ENGINE_PREF_KEY and are written only on an explicit change.
var PREF_FIELDS = ['cores', 'hashMB', 'turnMs', 'rule', 'lang', 'theme',
                   'cards', 'customBase', 'aiB', 'aiW', 'linkAuto', 'linkClicks',
                   'candRange', 'maxDepth', 'maxNodes', 'uiFont'];
function prefsAll() {
  var o = null;
  try { o = JSON.parse(localStorage.getItem(PREFS_KEY) || 'null'); } catch (e) { o = null; }
  return (o && typeof o === 'object') ? o : {};
}
function prefGet(k, def) {
  var o = prefsAll();
  return (o[k] === undefined || o[k] === null) ? def : o[k];
}
function prefSet(k, v) {
  try {
    var o = prefsAll();
    if (v === undefined) delete o[k]; else o[k] = v;
    localStorage.setItem(PREFS_KEY, JSON.stringify(o));
  } catch (e) {}
}
function prefsSyncFromS() {
  try {
    var o = prefsAll(), ch = false;
    PREF_FIELDS.forEach(function (k) {
      if (S[k] === undefined) return;
      if (k === 'cores' && !(S[k] >= MIN_THREADS)) return;
      if (k === 'hashMB' && !(S[k] >= 1)) return;
      var a = S[k], b = o[k];
      if (typeof a === 'object') { if (JSON.stringify(a) !== JSON.stringify(b)) { o[k] = a; ch = true; } }
      else if (a !== b) { o[k] = a; ch = true; }
    });
    if (ch) localStorage.setItem(PREFS_KEY, JSON.stringify(o));
  } catch (e) {}
}
function prefsApplyToS() {
  try {
    var o = prefsAll();
    PREF_FIELDS.forEach(function (k) {
      if (o[k] === undefined || !S.hasOwnProperty(k)) return;
      var v = S[k];
      var bad = (v === undefined || v === null || v === '');
      if (k === 'cores') bad = !(v >= MIN_THREADS);
      if (k === 'hashMB') bad = !(v >= 1);
      if (k === 'cards') bad = !v || typeof v !== 'object';
      if (bad) S[k] = o[k];
    });
  } catch (e) {}
}
// Threads / hash: engine parameters, not UI state. One dedicated key (ENGINE_PREF_KEY) is the
// single source of truth; only an explicit user change or the factory default writes it, and
// every boot / host-dispatch path reads it.
var ENGINE_PREF_KEY = 'gbcalc.engine.v1';
function enginePrefAll() {
  var o = null;
  try { o = JSON.parse(localStorage.getItem(ENGINE_PREF_KEY) || 'null'); } catch (e) { o = null; }
  return (o && typeof o === 'object') ? o : null;
}
// Read: accept only already-valid values from the dedicated key (no merging); 0 = fall back.
function enginePrefGet() {
  var o = enginePrefAll() || {};
  return { cores: (o.cores >= MIN_THREADS) ? o.cores : 0,
           hashMB: (o.hashMB >= 1) ? o.hashMB : 0 };
}
// Write: the only entry point. Keeps the old value when cores/hashMB are invalid.
function enginePrefSet(cores, hashMB) {
  var o = enginePrefAll() || {};
  if (cores >= MIN_THREADS) o.cores = cores;
  if (hashMB >= 1) o.hashMB = hashMB;
  o.ts = Date.now();
  try { localStorage.setItem(ENGINE_PREF_KEY, JSON.stringify(o)); } catch (e) {}
}

var WEIGHTS_PREF_KEY = 'gbcalc.engine.weights';
var VARIANT_PREF_KEY = 'gbcalc.engine.variant';
function variantPrefGet() {
  try { var v = localStorage.getItem(VARIANT_PREF_KEY); return v || ''; } catch (e) { return ''; }
}
function variantPrefSet(v) { try { localStorage.setItem(VARIANT_PREF_KEY, v || ''); } catch (e) {} }
function weightsPrefGet() {
  try {
    var v = localStorage.getItem(WEIGHTS_PREF_KEY);
    return (v === 'nnue' || v === 'classic') ? v : '';
  } catch (e) { return ''; }
}
function weightsPrefSet(v) {
  try {
    if (v === 'nnue' || v === 'classic') localStorage.setItem(WEIGHTS_PREF_KEY, v);
  } catch (e) {}
}
// One-time migration: when the key does not exist yet, seed it with the valid values from the
// legacy prefs / settings.v1 (leave it empty when neither has a valid value, so an explicit
// user change writes it later).
function enginePrefEnsure() {
  if (enginePrefAll()) return;
  var pc = prefGet('cores', 0), ph = prefGet('hashMB', 0);
  if (!(pc >= MIN_THREADS) || !(ph >= 1)) {
    try {
      var s = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
      if (!(pc >= MIN_THREADS) && s.cores >= MIN_THREADS) pc = s.cores;
      if (!(ph >= 1) && s.hashMB >= 1) ph = s.hashMB;
    } catch (e) {}
  }
  if (pc >= MIN_THREADS || ph >= 1) enginePrefSet(pc, ph);
}
// Align this page's S engine fields with the source of truth (only when the key holds a valid
// value). Called on boot / link-mode switch / before every save().
function enginePrefApplyToS() {
  if (S.hasOwnProperty('cores')) { var c = enginePrefGet().cores; if (c >= MIN_THREADS) S.cores = c; }
  if (S.hasOwnProperty('hashMB')) { var h = enginePrefGet().hashMB; if (h >= 1) S.hashMB = h; }
}

function savePins() { prefSet('pins', CARD_PIN); }

var CARD_PIN = (function () {
  var p = prefGet('pins', null);
  if (p && typeof p === 'object') {
    var o = {};
    for (var k in p) o[k] = !!p[k];
    return o;
  }
  return { engine: true };
})();

function cardVis() {

  if (S.cards && S.cards.curve !== undefined) S.cards = null;
  if (!S.cards || typeof S.cards !== 'object') S.cards = {};
  CARD_IDS.forEach(function (id) {
    if (S.cards[id] === undefined) S.cards[id] = DEFAULT_CARDS[id];
  });
  return S.cards;
}
function applyCardVis() {
  if (SET_MODE) return;   // the settings page has no card docks; its embedded copy stays visible
  var v = cardVis();
  CARD_IDS.forEach(function (id) {
    var el = document.querySelector('.card[data-id="' + id + '"]');
    if (!el) return;
    if (RVA_MODE && RVA.anaOpen && id === 'analysis') { el.hidden = false; return; }
    el.hidden = !v[id];
  });
  buildCardMenu();
  syncDocks();

  syncPinKeys();
}

// ---- settings window (its own WebView, ?set=1) ------------------------------------------------
// Preferences live in a second WebView window that the host creates (width = 0.4 of the main
// window, same height, fixed ratio). The page runs this same file in SET_MODE: it shows the key
// list and, behind the Theme key, the theme page / palette. Cards keep living in the main window - the keys
// here only decide whether a card is visible there.
//
// State sharing: the settings page must never write the big gbcalc.settings.v1 snapshot (it would
// clobber engine fields it never touched), so it writes a narrow patch that the main page applies
// on the storage event. Writes are memoised, so an apply never echoes back.
var SETKEY = 'gbcalc.setwin.v1';
var __patchLast = '';
var __mainPatchLast = '';   // memo for the mainSync broadcast (main -> settings window)
var __linkPatchLast = '';   // memo for the link window's settingsPatch (link -> main)

function setPatchNow() {
  var cv = cardVis();
  return {
    lang: S.lang,
    theme: S.theme,
    customBase: S.customBase || '',
    cssVars: S.cssVars || null,
    boardColor: S.boardColor || '',
    pageBgColor: S.pageBgColor || '',
    customColors: S.customColors || null,
    cards: { engine: cv.engine ? 1 : 0, analysis: cv.analysis ? 1 : 0, setup: cv.setup ? 1 : 0 },
    mode: S.mode, rule: +S.rule, turnMs: +S.turnMs,
    aiB: !!S.aiB, aiW: !!S.aiW, bgThink: !!S.bgThink, dynTime: S.dynTime !== false,
    cores: +S.cores || 0, hashMB: +S.hashMB || 0,
    variant: S.variant || '', weights: S.weights || '',
    candRange: (S.candRange === undefined || S.candRange === null) ? null : +S.candRange,
    nbest: +S.nbest || 1, maxDepth: +S.maxDepth || 0, maxNodes: +S.maxNodes || 0,
    showNum: !!S.showNum, previewOn: S.previewOn !== false, undoMark: S.undoMark !== false,
    logOn: S.logOn !== false, codeOn: S.codeOn !== false, coordOn: S.coordOn !== false,
    uiFont: fontCfg()
  };
}
// fields the settings window is allowed to write back into the stored snapshot
function setSyncFields() {
  return ['lang', 'theme', 'customBase', 'cssVars', 'boardColor', 'pageBgColor', 'customColors',
          'mode', 'rule', 'turnMs', 'aiB', 'aiW', 'bgThink', 'dynTime', 'cores', 'hashMB',
          'variant', 'weights', 'candRange', 'nbest', 'maxDepth', 'maxNodes', 'showNum', 'previewOn', 'undoMark',
          'logOn', 'codeOn', 'coordOn',
          'uiFont'];
}
function setPatchWrite() {
  if (!SET_MODE) return;   // patch key: settings window writes, main pages only read
  try {
    var p = setPatchNow();
    var j = JSON.stringify(p);
    if (j !== __patchLast) {
      __patchLast = j;
      p.seq = Date.now();
      var pj = JSON.stringify(p);
      localStorage.setItem(SETKEY, pj);
      // deterministic channel: the host relays the patch to the other pages (the
      // cross-window storage event proved unreliable between WebView2 controllers)
      if (SET_MODE && HOST) { try { tellHost({ type: 'settingsPatch', patch: pj }); } catch (eP) {} }
    }
    // persistence: merge only the fields this window owns into the stored snapshot,
    // so the main window's play state can never be clobbered from here
    var st = null;
    try { st = JSON.parse(localStorage.getItem(settingsKey()) || 'null'); } catch (e2) { st = null; }
    if (!st || typeof st !== 'object') st = {};
    var ch = false;
    setSyncFields().forEach(function (k) {
      if (S[k] === undefined) return;
      if (JSON.stringify(st[k]) !== JSON.stringify(S[k])) { st[k] = S[k]; ch = true; }
    });
    if (ch) localStorage.setItem(settingsKey(), JSON.stringify(st));
  } catch (e) {}
}
// fromMain: this page is FOLLOWING the main window (mainSync / boot snapshot). Never let a
// followed patch force a mode switch: doing so made the prewarmed settings page rewrite the
// main window's "place" mode back to "pve" whenever it booted a moment late.
function setPatchApply(p, fromMain, skipLook) {
  if (!p) return;
  var langCh = false, lookCh = false, cardCh = false, setupCh = false, engCh = false;
  var fontCh = false;
  var lg = (p.lang === 'en') ? 'en' : (p.lang === 'zh' ? 'zh' : '');
  if (lg && lg !== S.lang) { S.lang = lg; langCh = true; }
  // A SETKEY patch left over from an older session must not repaint the freshly loaded
  // snapshot: the settings window also merges these fields into gbcalc.settings.v1, so at
  // boot the stored snapshot is the newer authority for everything look-related.
  if (!skipLook) {
    if (p.theme && p.theme !== S.theme) { S.theme = p.theme; lookCh = true; }
    if (p.customBase && p.customBase !== S.customBase) { S.customBase = p.customBase; lookCh = true; }
    if (p.cssVars !== undefined &&
        JSON.stringify(p.cssVars || null) !== JSON.stringify(S.cssVars || null)) { S.cssVars = p.cssVars; lookCh = true; }
    if (typeof p.boardColor === 'string' && p.boardColor !== S.boardColor) { S.boardColor = p.boardColor; lookCh = true; }
    if (typeof p.pageBgColor === 'string' && p.pageBgColor !== S.pageBgColor) { S.pageBgColor = p.pageBgColor; lookCh = true; }
    if (p.customColors && JSON.stringify(p.customColors) !== JSON.stringify(S.customColors || null)) {
      S.customColors = p.customColors; lookCh = true;
    }
  }
  if (p.cards) {
    var cv = cardVis();
    ['engine', 'analysis', 'setup'].forEach(function (id) {
      var want = p.cards[id] ? 1 : 0;
      if ((cv[id] ? 1 : 0) !== want) { cv[id] = want; cardCh = true; }
    });
  }
  // ---- setup fields (embedded setup card in the settings window) ----
  if (p.mode === 'pve' || p.mode === 'place' || p.mode === 'endgame') {
    if (S.mode !== p.mode) {
      S.mode = p.mode; setupCh = true;
      try { if (S.mode !== 'pve') { G.heat = []; G.nums = []; } } catch (eM) {}
    }
  }
  if (p.rule !== undefined && p.rule !== null && +p.rule >= 0 && +p.rule <= 2 && +p.rule !== +S.rule) {
    S.rule = +p.rule; setupCh = true;
    try { saveRuleGlobal(S.rule); applyRuleHint(); forbiddenMarksInvalidate(); recomputeOver(); } catch (eR) {}
  }
  if (p.turnMs !== undefined && p.turnMs !== null && +p.turnMs >= 200 && +p.turnMs <= 300000 &&
      Math.round(+p.turnMs) !== +S.turnMs) { S.turnMs = Math.round(+p.turnMs); setupCh = true; }
  if (typeof p.aiB === 'boolean' || typeof p.aiW === 'boolean') {
    var nb = (typeof p.aiB === 'boolean') ? p.aiB : !!S.aiB;
    var nw = (typeof p.aiW === 'boolean') ? p.aiW : !!S.aiW;
    if (nb !== !!S.aiB || nw !== !!S.aiW) {
      setAiSides(nb, nw); setupCh = true;
      // same semantics as the main window's own aiSideToggle: back to pve, unpause a
      // both-AI game, so the change actually DRIVES the engine, not just the labels
      if (!fromMain) {
        try { if (S.mode !== 'pve') S.mode = 'pve'; } catch (eA1) {}
        try { if (aiVsAi()) S.paused = false; } catch (eA2) {}
        try { coachPauseByAiVsAi(); } catch (eA3) {}
      }
    }
  }
  if (p.bgThink !== undefined && p.bgThink !== null && !!p.bgThink !== !!S.bgThink) {
    S.bgThink = !!p.bgThink; setupCh = true;
    try { if (!S.bgThink) { bgThinkStop(); bgThinkHaltEngine(); } } catch (eB1) {}
  }
  if (p.dynTime !== undefined && p.dynTime !== null && !!p.dynTime !== (S.dynTime !== false)) {
    S.dynTime = !!p.dynTime; setupCh = true;
  }
  if (p.cores !== undefined && +p.cores >= 1 && +p.cores !== +S.cores) { S.cores = +p.cores | 0; setupCh = true; engCh = true; }
  if (p.hashMB !== undefined && +p.hashMB >= 16 && +p.hashMB !== +S.hashMB) { S.hashMB = +p.hashMB; setupCh = true; engCh = true; }
  if (typeof p.variant === 'string' && p.variant && p.variant !== S.variant) {
    S.variant = p.variant; setupCh = true; engCh = true;
    try { variantPrefSet(S.variant); } catch (eV1) {}
  }
  if ((p.weights === 'nnue' || p.weights === 'classic') && p.weights !== S.weights) {
    S.weights = p.weights; setupCh = true; engCh = true;
    try { weightsPrefSet(S.weights); } catch (eW1) {}
  }
  if (p.candRange !== undefined && p.candRange !== null && isFinite(+p.candRange) && +p.candRange !== +S.candRange) {
    S.candRange = +p.candRange; setupCh = true; engCh = true;
  }
  if (p.nbest !== undefined && +p.nbest >= 1 && +p.nbest <= 8 && Math.round(+p.nbest) !== +S.nbest) {
    S.nbest = Math.round(+p.nbest); setupCh = true;
  }
  if (p.maxDepth !== undefined && isFinite(+p.maxDepth) && (+p.maxDepth | 0) !== +(S.maxDepth || 0)) {
    S.maxDepth = +p.maxDepth | 0; setupCh = true; engCh = true;
  }
  if (p.maxNodes !== undefined && isFinite(+p.maxNodes) && (+p.maxNodes | 0) !== +(S.maxNodes || 0)) {
    S.maxNodes = +p.maxNodes | 0; setupCh = true; engCh = true;
  }
  if (p.showNum !== undefined && p.showNum !== null && !!p.showNum !== !!S.showNum) { S.showNum = !!p.showNum; setupCh = true; }
  if (p.previewOn !== undefined && p.previewOn !== null && !!p.previewOn !== (S.previewOn !== false)) { S.previewOn = !!p.previewOn; setupCh = true; }
  if (p.undoMark !== undefined && p.undoMark !== null && !!p.undoMark !== (S.undoMark !== false)) { S.undoMark = !!p.undoMark; setupCh = true; }
  if (p.logOn !== undefined && p.logOn !== null && !!p.logOn !== (S.logOn !== false)) { S.logOn = !!p.logOn; setupCh = true; }
  if (p.codeOn !== undefined && p.codeOn !== null && !!p.codeOn !== (S.codeOn !== false)) { S.codeOn = !!p.codeOn; setupCh = true; }
  if (p.coordOn !== undefined && p.coordOn !== null && !!p.coordOn !== (S.coordOn !== false)) { S.coordOn = !!p.coordOn; setupCh = true; }
  if (p.uiFont && typeof p.uiFont === 'object') {
    var nf = normalizeFontCfg(p.uiFont);
    if (JSON.stringify(nf) !== JSON.stringify(fontCfg())) { S.uiFont = nf; fontCh = true; }
  }

  if (!langCh && !lookCh && !cardCh && !setupCh && !fontCh) return;
  if (SET_MODE) {   // settings page: light path (no board / engine on this side)
    try { if (lookCh) applyTheme(); } catch (eS1) {}
    try { syncSetSetup(); syncSetKeys(); } catch (eS2) {}
    try { if (fontCh) applyFontPrefs(); } catch (eS3) {}
    // following the main window must not write a patch back: the settings page may still
    // hold a boot-time snapshot and would echo stale play state over the main window.
    if (!fromMain) { try { save(); } catch (eS4) {} }
    return;
  }
  try { if (fontCh) applyFontPrefs(); } catch (eF0) {}
  try { if (lookCh) applyTheme(); } catch (e1) {}
  try { if (cardCh) applyCardVis(); } catch (e2) {}
  try { if (engCh) applyEngineConfig(); } catch (e5) {}
  try { if (setupCh || langCh) { refreshUI(); syncSideUI(); } } catch (e3) {}
  try { if (setupCh) applyShowOptions(); } catch (eSO2) {}
  try { if (setupCh) { syncSetSetup(); paint(); } } catch (e6) {}
  // a settings-driven change can hand the move to an engine side: make it move NOW
  try { if (setupCh && !G.busy) maybeAi(); } catch (e8) {}
  try { if (langCh) applyLang(); } catch (e7) {}
  // the review / vision windows only FOLLOW the settings visually - they must never write
  // their own (stale, theme-normalised) snapshot back over the master state
  // The review main window (RVA) only follows settings: it has not loaded a full settings snapshot, so it must never save the whole package back
  if (!RV_MODE && !VIS_MODE && !RVA_MODE) { try { save(); } catch (e4) {} }
}

// main window: ask the host to raise the settings window (it owns that WebView)
function openSettingsWindow() {
  if (HOST) { tellHost({ type: 'openSettings' }); return; }
  try { window.open('calc.html?set=1', '_blank', 'width=512,height=900'); } catch (e) {}
}

// ---- settings page (?set=1) -------------------------------------------------------------------
function buildSetPane() {
  var host = document.createElement('div');
  host.id = 'setPane';
  host.innerHTML =
    // the key rows and the setup sections live in ONE scroll container
    '<div class="sp-scroll">' +
      '<div class="sp-rows">' +
        '<div class="sp-row">' +
          '<button id="sp_color" class="sp-key"><span class="sp-kn" id="t_spColor">主题</span></button>' +
          '<button id="sp_font" class="sp-key"><span class="sp-kn" id="t_spFont">字体</span></button>' +
          // The About page belongs only to the Review Analysis program; it does not appear in trainer Settings (both share the same ui.pak)
          (RVA_MODE ? '<button id="sp_about" class="sp-key"><span class="sp-kn" id="t_spAbout">关于</span></button>' : '') +
          '<button id="sp_lang" class="sp-key sp-keylang"><b class="sp-v" id="spLangVal">EN</b></button>' +
        '</div>' +
        '<div class="sp-sec">' +
          '<div class="sec-h"><span class="sec-t" id="t_spCards">窗口功能卡片展示</span></div>' +
          '<div class="sp-row">' +
            '<button class="sp-tgl" data-card="engine"><span class="sw"><i></i></span><span class="sp-kn" id="t_spEngine">引擎仪表盘</span></button>' +
            '<button class="sp-tgl" data-card="analysis"><span class="sw"><i></i></span><span class="sp-kn" id="t_spAnalysis">计算评估</span></button>' +
            '<button class="sp-tgl" data-card="setup"><span class="sw"><i></i></span><span class="sp-kn" id="t_spSetup">对局设置</span></button>' +
          '</div>' +
        '</div>' +
      '</div>' +
      '<div class="sp-setup" id="spSetupBody"></div>' +
    '</div>' +
    '<div class="sp-color" id="spColorBox">' +
      '<div class="sp-color-h"><button id="sp_back" class="btn sq2">&lt;</button>' +
        '<span class="sp-ttl" id="t_spColorTtl">主题</span></div>' +
    '</div>' +
    '<div class="sp-font" id="spFontBox">' +
      '<div class="sp-color-h"><button id="spf_back" class="btn sq2">&lt;</button>' +
        '<span class="sp-ttl" id="t_spFontTtl">字体设置</span></div>' +
      '<div class="spf-body">' +
        '<div class="spf-size">' +
          '<div class="spf-lbl" id="t_fontSize">字体大小</div>' +
          '<div class="spf-seg" id="spf_size">' +
            '<button data-size="small" id="t_fontSmall">较小</button>' +
            '<button data-size="normal" id="t_fontNormal">合适</button>' +
            '<button data-size="large" id="t_fontLarge">较大</button>' +
          '</div>' +
        '</div>' +
        // Redesigned (user request): the whole block below is one large panel - three pale sky-blue tabs at the top
        // (System / Hints / Stones), in the middle a scrolling box showing fonts row by row 'like a Word font list',
        // at the bottom the current selection + OK; the Stones tab shows black / white stone previews + S/M/L below the box.
        '<div class="spf-panel">' +
          '<div class="spf-tabs" id="spf_tabs">' +
            '<button type="button" data-tab="ui" id="t_fontTabUi">系统</button>' +
            '<button type="button" data-tab="log" id="t_fontTabLog">提示</button>' +
            '<button type="button" data-tab="num" id="t_fontTabNum">棋子</button>' +
          '</div>' +
          '<div class="spf-list" id="spf_list"></div>' +
          // Redesign 2 (user request): remove the fixed bottom 1/3 - the font list fills the remaining height,
          // the bottom is just one settings row: weight (5-dot slider) + italic + OK.
          // The Stones tab has one more row: above = weight / italic, below = black & white previews + S/M/L + realistic/flat + OK.
          '<div class="spf-foot">' +
            '<div class="spf-fbar" id="spf_fbar1">' +
              '<div class="spf-wlbl">' +
                '<span class="spf-lbl2" id="t_fontWeight">粗细</span>' +
                '<b class="spf-wname" id="spf_wNow"></b>' +
              '</div>' +
              '<div class="spf-wsl" id="spf_weight" role="slider" aria-valuemin="1" aria-valuemax="5" aria-valuenow="2">' +
                '<i class="spf-wsl-line"></i>' +
                '<button type="button" class="spf-wdot" data-weight="300"></button>' +
                '<button type="button" class="spf-wdot" data-weight="400"></button>' +
                '<button type="button" class="spf-wdot" data-weight="500"></button>' +
                '<button type="button" class="spf-wdot" data-weight="700"></button>' +
                '<button type="button" class="spf-wdot" data-weight="900"></button>' +
              '</div>' +
              '<button type="button" id="spf_italic" class="spf-it" aria-pressed="false">斜体</button>' +
              '<button type="button" id="spf_ok" class="btn spf-ok">确定</button>' +
            '</div>' +
            '<div class="spf-fbar spf-fbar-stone" id="spf_stoneRow" hidden>' +
              '<div class="spf-stones flat" id="spf_stones" hidden>' +
                '<div class="spf-stone blk"><span id="spf_stone_b">1</span></div>' +
                '<div class="spf-stone wht"><span id="spf_stone_w">2</span></div>' +
              '</div>' +
              '<div class="spf-seg spf-numseg" id="spf_numsize" hidden>' +
                '<button type="button" data-numsize="small" id="t_fontNumSmall">小</button>' +
                '<button type="button" data-numsize="normal" id="t_fontNumNormal">中</button>' +
                '<button type="button" data-numsize="large" id="t_fontNumLarge">大</button>' +
              '</div>' +
              '<div class="spf-seg spf-stoneseg" id="spf_stonestyle" hidden>' +
                '<button type="button" data-stone="real" id="t_fontStoneReal">仿真</button>' +
                '<button type="button" data-stone="jade" id="t_fontStoneJade">玉石</button>' +
                '<button type="button" data-stone="flat" id="t_fontStoneFlat">扁平</button>' +
              '</div>' +
            '</div>' +
          '</div>' +
        '</div>' +
      '</div>' +
    '</div>' +
    '<div class="sp-about" id="spAboutBox">' +
      '<div class="sp-color-h"><button id="spa_back" class="btn sq2">&lt;</button>' +
        '<span class="sp-ttl" id="t_spAboutTtl">关于</span></div>' +
      '<div class="spa-body" id="spa_body"></div>' +
    '</div>';
  document.body.appendChild(host);

  // ---- Wide landscape Settings window (like Windows Settings): left nav + right pages ----
  var nav = document.createElement('nav');
  nav.className = 'sp-nav';
  nav.innerHTML =
    '<button type="button" class="sp-nav-item on" id="sp_engine" data-page="engine"><span class="sp-kn" id="t_spEnginePage">引擎</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_font" data-page="font"><span class="sp-kn" id="t_spFont">字体</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_color" data-page="theme"><span class="sp-kn" id="t_spColor">主题</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_display" data-page="display"><span class="sp-kn" id="t_spDisplay">显示</span></button>' +
    '<button type="button" class="sp-nav-item" id="sp_about" data-page="about"><span class="sp-kn" id="t_spAbout">关于</span></button>' +
    '<span class="grow"></span>' +
    '<button type="button" class="sp-nav-item sp-langbtn" id="sp_lang"><b class="sp-v" id="spLangVal">EN</b></button>';
  host.insertBefore(nav, host.firstChild);

  var main = document.createElement('div');
  main.className = 'sp-main';
  host.appendChild(main);
  function mkPage(name, on) {
    var p = document.createElement('div');
    p.className = 'sp-page' + (on ? ' on' : '');
    p.setAttribute('data-page', name);
    p.id = 'spPage' + name.charAt(0).toUpperCase() + name.slice(1);
    main.appendChild(p);
    return p;
  }
  var pEngine = mkPage('engine', true);
  var pFont = mkPage('font');
  var pTheme = mkPage('theme');
  var pDisplay = mkPage('display');
  var pAbout = mkPage('about');

  // Theme page: place the palette body directly (no separate title / back row)
  var colorBox = document.getElementById('spColorBox');
  var colorHead = colorBox ? colorBox.querySelector('.sp-color-h') : null;
  if (colorHead) colorHead.remove();
  if (colorBox) { colorBox.className = 'sp-page-fill'; pTheme.appendChild(colorBox); }
  var cp = document.getElementById('colorPop');
  if (cp && colorBox) { colorBox.appendChild(cp); cp.hidden = true; }

  // Font page: remove old title / back key, content fills the right side
  var fontBox = document.getElementById('spFontBox');
  var fontHead = fontBox ? fontBox.querySelector('.sp-color-h') : null;
  if (fontHead) fontHead.remove();
  if (fontBox) { fontBox.className = 'sp-page-fill'; pFont.appendChild(fontBox); }

  // About page: likewise text only, scrollable
  var aboutBox = document.getElementById('spAboutBox');
  var aboutHead = aboutBox ? aboutBox.querySelector('.sp-color-h') : null;
  if (aboutHead) aboutHead.remove();
  if (aboutBox) { aboutBox.className = 'sp-page-fill'; pAbout.appendChild(aboutBox); }

  // Window Card Display: merged into the Display page (no such option in review)
  var scroll = host.querySelector('.sp-scroll');
  var cardSec = scroll ? scroll.querySelector('.sp-rows .sp-sec') : null;
  if (scroll) scroll.remove();

  // Engine / Display pages: move the sections from the Game Setup card into the corresponding right-side pages
  var sc = document.querySelector('.card[data-id="setup"]');
  if (sc) {
    var engHost = document.createElement('div');
    engHost.className = 'sp-page-scroll sp-setup';
    pEngine.appendChild(engHost);
    var disHost = document.createElement('div');
    disHost.className = 'sp-page-scroll sp-setup';
    pDisplay.appendChild(disHost);
    function embedSec(sec, into) {
      if (!sec || !into) return;
      var w = document.createElement('section');
      w.className = 'card sp-embed';
      w.appendChild(sec);
      into.appendChild(w);
    }
    // Grab all nodes before moving: once a section leaves sc, sc.querySelector can no longer find it
    var gameSec = sc.querySelector('.sec[data-sec="game"]');
    var engSec = sc.querySelector('.sec[data-sec="engine"]');
    var viewSec = sc.querySelector('.sec[data-sec="view"]');
    var powerGrp = sc.querySelector('#powerGrp');
    embedSec(gameSec, engHost);
    embedSec(engSec, engHost);
    embedSec(powerGrp, engHost);
    embedSec(viewSec, disHost);
    if (cardSec && !RVA_MODE) {
      var cardWrap = document.createElement('div');
      cardWrap.className = 'sp-rows';
      cardWrap.appendChild(cardSec);
      disHost.appendChild(cardWrap);
    }
    sc.remove();
  }
}

// Settings page switching: highlight the left nav + show only the corresponding page on the right
function spShowPage(name) {
  var pane = document.getElementById('setPane');
  if (!pane) return;
  [].forEach.call(pane.querySelectorAll('.sp-nav-item[data-page]'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-page') === name);
  });
  [].forEach.call(pane.querySelectorAll('.sp-page'), function (p) {
    p.classList.toggle('on', p.getAttribute('data-page') === name);
  });
}

function setColorView(on) {
  if (!on) { try { closeColorPop(); } catch (eC0) {} return; }
  spShowPage('theme');
  try { openColorPop(); } catch (eC1) {}
}

// ---- settings: About page (right-side page, no back key / title row) ----
function setAboutView(on) {
  if (!on) return;
  spShowPage('about');
  try { RVA_MODE ? renderReviewAbout() : renderTrainerSettingsAbout(); } catch (eA0) {}
}

// About pane in the trainer settings: this application only, with no extra edition note.
function renderTrainerSettingsAbout() {
  var b = document.getElementById('spa_body');
  if (!b) return;
  var desc = (S.lang === 'en')
    ? 'Gomoku trainer · Desktop GomokuTrainer'
    : '五子棋训练器 · Desktop GomokuTrainer';
  b.innerHTML =
    '<div class="ab-app">' + escHtml(T('aboutApp')) + '</div>' +
    '<div class="ab-ver">' + escHtml(T('aboutVer')) + ' <b>v' + escHtml(APP_VERSION) + '</b></div>' +
    '<div class="ab-note">' + escHtml(desc) + '</div>' +
    renderAboutSys();
}
function renderReviewAbout() {
  var body = document.getElementById('spa_body');
  if (!body) return;
  var h = '';
  h += '<div class="ab-app">' + escHtml(T('raApp')) + '</div>';
  h += '<div class="ab-ver">' + escHtml(T('aboutVer')) + ' <b>v' + escHtml(APP_VERSION) + '</b></div>';
  h += '<div class="ab-lic">' + escHtml(T('raTag')) + '</div>';
  h += renderAboutSys();
  h += '<div class="ab-h2">' + escHtml(T('aboutGuide')) + '</div>';
  (T('raGuideList') || []).forEach(function (sec) {
    h += '<div class="ab-g-sec"><div class="ab-g-t">' + escHtml(sec.t) + '</div>';
    (sec.ps || []).forEach(function (p) { h += '<p class="ab-g-p">' + abEsc(p) + '</p>'; });
    h += '</div>';
  });
  h += '<div class="ab-h2">' + escHtml(T('aboutFeat')) + '</div><ul class="ab-ul">';
  (T('raFeatList') || []).forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
  h += '</ul>';
  h += '<div class="ab-h2">' + escHtml(T('aboutOss')) + '</div>';
  h += '<table class="ab-tb"><tbody>';
  (T('aboutOssList') || []).forEach(function (r) {
    h += '<tr><td class="ab-n">' + abEsc(r[0]) + '</td><td class="ab-d">' + abEsc(r[1]) +
         '</td><td class="ab-l">' + abEsc(r[2]) + '</td></tr>';
  });
  h += '</tbody></table>';
  h += '<div class="ab-lic">' + escHtml(T('aboutOssNote')) + '</div>';
  h += '<div class="ab-h2">' + escHtml(T('aboutLic')) + '</div>';
  h += '<div class="ab-lic">' + abEsc(T('aboutLicText')) + '</div>';
  h += '<div class="ab-h2">' + escHtml(T('aboutUpdates')) + '</div>';
  (T('raUpdateList') || []).forEach(function (sec) {
    var items = (sec && sec.items) || [];
    if (!items.length) return;
    if (sec.v) h += '<div class="ab-vtag">v' + escHtml(sec.v) + '</div>';
    h += '<ul class="ab-ul ab-news">';
    items.forEach(function (x) { h += '<li>' + abEsc(x) + '</li>'; });
    h += '</ul>';
  });
  body.innerHTML = h;
}

// ---- settings: font page ---------------------------------------------------------------
function setFontView(on) {
  if (!on) return;
  spShowPage('font');
  try { syncFontPane(); } catch (eSF0) {}
  try { spfLoadLocalFonts(); } catch (eSF1) {}
}

var SPF_LOCAL_FONTS = null;
var SPF_FALLBACK_FONTS = [
  'Microsoft YaHei', 'Microsoft JhengHei', 'SimSun', 'SimHei', 'KaiTi', 'FangSong', 'DengXian',
  'Source Han Sans SC', 'Source Han Serif SC', 'Noto Sans SC', 'Noto Serif SC',
  'Consolas', 'Cascadia Mono', 'Segoe UI', 'Arial', 'Times New Roman', 'Georgia',
  'Verdana', 'Tahoma', 'Trebuchet MS', 'Cambria', 'Calibri'
];
function spfFontNames() {
  var out = [], seen = {};
  function add(n) {
    n = String(n || '').trim();
    if (!n || seen[n]) return;
    seen[n] = 1; out.push(n);
  }
  (SPF_FALLBACK_FONTS || []).forEach(add);
  (SPF_LOCAL_FONTS || []).forEach(add);
  return out.sort(function (a, b) { return a.localeCompare(b); });
}
function spfLoadLocalFonts() {
  spfRenderList();
  if (SPF_LOCAL_FONTS || !window.queryLocalFonts) return;
  try {
    window.queryLocalFonts().then(function (list) {
      var names = [];
      (list || []).forEach(function (f) { if (f && f.family) names.push(f.family); });
      SPF_LOCAL_FONTS = names;
      spfRenderList(true);
    }).catch(function () { SPF_LOCAL_FONTS = []; });
  } catch (e) { SPF_LOCAL_FONTS = []; }
}
function spfSetSeg(id, attr, val) {
  var box = document.getElementById(id);
  if (!box) return;
  [].forEach.call(box.querySelectorAll('button'), function (b) {
    b.classList.toggle('on', b.getAttribute(attr) === val);
  });
}

// Redesigned (user request): Font page becomes three tabs System / Hints / Stones + a Word-style font list.
// Each row of the list renders its sample in that font (font name + sample text); clicking a row selects and previews it,
// OK at the bottom actually commits the preference; the Stones tab additionally gives black / white previews and S / M / L.
var SPF_TAB = 'ui';
var SPF_PICK = { ui: '', log: '', num: '' };
var SPF_PICK_SIZE = 'normal';
var SPF_PICK_W = { ui: 400, log: 400, num: 700 };
var SPF_PICK_I = { ui: false, log: false, num: false };
var STONE_KINDS = ['real', 'jade', 'flat'];
var SPF_PICK_STONE = 'flat';
var SPF_COMMIT = null;          // last committed config seen by the pane
var SPF_LIST_SIG = '';          // avoids rebuilding the list on every patch
var SPF_OK_TIMER = 0;

// All three tabs share one font list: the System tab can also pick the commercial / local fonts from the Hints tab.
function spfEnts(tab) {
  var out = [{ v: '', n: T('fontDefault') }];
  var names = spfFontNames();
  var cur = String(SPF_PICK[tab] || '').trim();
  if (cur && names.indexOf(cur) < 0) names.push(cur);
  names.sort(function (a, b) { return a.localeCompare(b); });
  names.forEach(function (n) { out.push({ v: n, n: n }); });
  return out;
}
function spfFam(tab, v) {
  var dflt = (tab === 'num') ? FONT_NUM_DEFAULT : FONT_UI_DEFAULT;
  return v ? fontFamilyCss(v, dflt) : dflt;
}
function spfSample(tab) {
  if (tab === 'log') return T('fontSampleLog');
  if (tab === 'num') return T('fontSampleNum');
  return T('fontSampleUi');
}
function spfRenderList(force) {
  var box = document.getElementById('spf_list');
  if (!box) return;
  var ents = spfEnts(SPF_TAB);
  var w = SPF_PICK_W[SPF_TAB] || FONT_WEIGHT_DEFAULT;
  var ital = !!SPF_PICK_I[SPF_TAB];
  var sig = SPF_TAB + '|' + ents.length + '|' + (SPF_PICK[SPF_TAB] || '') + '|' + S.lang +
            '|' + w + '|' + (ital ? 1 : 0);
  if (!force && SPF_LIST_SIG === sig) return;
  SPF_LIST_SIG = sig;
  var sample = spfSample(SPF_TAB);
  var frag = document.createDocumentFragment();
  ents.forEach(function (e) {
    var b = document.createElement('button');
    b.type = 'button';
    b.className = 'spf-row';
    if (!e.v) b.classList.add('spf-def');   // Only the top 'Default font' row is sky blue
    b.setAttribute('data-v', e.v);
    b.style.fontFamily = spfFam(SPF_TAB, e.v);
    b.style.fontWeight = String(w);
    b.style.fontStyle = ital ? 'italic' : 'normal';
    if (e.v === (SPF_PICK[SPF_TAB] || '')) b.classList.add('on');
    var n = document.createElement('span');
    n.className = 'spf-row-n';
    n.textContent = e.n;
    var s = document.createElement('span');
    s.className = 'spf-row-s';
    s.textContent = sample;
    b.appendChild(n); b.appendChild(s);
    if (SPF_TAB === 'num') {
      try { s.style.fontSize = '1.02rem'; } catch (eNS) {}
    }
    frag.appendChild(b);
  });
  box.innerHTML = '';
  box.appendChild(frag);
  // keep the selected row in view after a pick / tab switch
  var on = box.querySelector('.spf-row.on');
  if (on && on.scrollIntoView) { try { on.scrollIntoView({ block: 'nearest' }); } catch (eSV) {} }
}
function spfStonePaint() {
  var scale = FONT_NUM_SCALE[SPF_PICK_SIZE] || FONT_NUM_SCALE.normal;
  var fam = spfFam('num', SPF_PICK.num);
  var w = SPF_PICK_W.num || FONT_NUM_WEIGHT_DEFAULT;
  var ital = !!SPF_PICK_I.num;
  var box = document.getElementById('spf_stones');
  if (box) {
    box.classList.toggle('real', SPF_PICK_STONE === 'real');
    box.classList.toggle('jade', SPF_PICK_STONE === 'jade');
    box.classList.toggle('flat', SPF_PICK_STONE === 'flat');
  }
  ['spf_stone_b', 'spf_stone_w'].forEach(function (id) {
    var e = document.getElementById(id);
    if (!e) return;
    e.style.fontFamily = fam;
    e.style.fontWeight = String(w);
    e.style.fontStyle = ital ? 'italic' : 'normal';
    e.style.fontSize = (2.7 * scale) + 'rem';
  });
}
function spfWeightName(w) {
  var n = Math.round(+w);
  if (n >= 900) return T('fontWBlack');
  if (n >= 700) return T('fontWBold');
  if (n >= 500) return T('fontWMedium');
  if (n >= 400) return T('fontWNormal');
  return T('fontWLight');
}
function spfFootSync() {
  var isNum = (SPF_TAB === 'num');
  function show(id, on) {
    var e = document.getElementById(id);
    if (!e) return;
    e.hidden = !on;
    e.style.display = on ? 'flex' : 'none';
  }
  var srow = document.getElementById('spf_stoneRow');
  if (srow) { srow.hidden = !isNum; srow.style.display = isNum ? 'flex' : 'none'; }
  show('spf_stones', isNum);
  show('spf_numsize', isNum);
  show('spf_stonestyle', isNum);
  // The OK key follows the tab: on the right end of the first settings row for System / Hints; far right of the stones row for Stones
  var ok = document.getElementById('spf_ok');
  var okRow = isNum ? srow : document.getElementById('spf_fbar1');
  if (ok && okRow && ok.parentNode !== okRow) okRow.appendChild(ok);
  spfSetSeg('spf_numsize', 'data-numsize', SPF_PICK_SIZE);
  spfSetSeg('spf_stonestyle', 'data-stone', SPF_PICK_STONE);
  spfSetSeg('spf_weight', 'data-weight', String(SPF_PICK_W[SPF_TAB]));
  var wi = FONT_WEIGHTS.indexOf(SPF_PICK_W[SPF_TAB]);
  var wsl = document.getElementById('spf_weight');
  if (wsl) wsl.setAttribute('aria-valuenow', String((wi >= 0 ? wi : 1) + 1));
  var wn = document.getElementById('spf_wNow');
  if (wn) wn.textContent = spfWeightName(SPF_PICK_W[SPF_TAB]);
  var it = document.getElementById('spf_italic');
  if (it) {
    var onI = !!SPF_PICK_I[SPF_TAB];
    it.classList.toggle('on', onI);
    it.setAttribute('aria-pressed', onI ? 'true' : 'false');
  }
  spfStonePaint();
  // The OK key has moved into this tab's row; the size / font are final at this point - fix the width once here.
  spfOkFixWidth();
}
function spfTabSet(tab) {
  if (tab !== 'ui' && tab !== 'log' && tab !== 'num') return;
  SPF_TAB = tab;
  [].forEach.call(document.querySelectorAll('#spf_tabs button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tab') === SPF_TAB);
  });
  spfRenderList(true);
  spfFootSync();
}
function spfPick(v) {
  SPF_PICK[SPF_TAB] = String(v || '');
  spfRenderList(true);
  spfFootSync();
}
var SPF_OK_MEAS = null;
// Clicking OK made the button longer and nudged neighbouring keys (user report)
// spfOkFlash temporarily swaps the button text to 'Applied / Applied'; with auto width it grows,
// shifting the other flex keys in the row. Compute a fixed width from the **wider** of OK / Applied,
// so the button's size stays constant and the flash only changes colour, not layout.
// Another fix (user: 'leave a little small space for the OK button'): do not hard-set width - that would eat the CSS padding
// and make text hug the edge. Set only minWidth (wider label + both sides' actual padding + 8px margin), keep width auto:
// for a short label the button just has a little extra whitespace
// (centred), for a long label it fits exactly; in both cases the width no longer changes.
function spfOkFixWidth() {
  var ok = document.getElementById('spf_ok');
  if (!ok) return;
  try {
    var st = window.getComputedStyle(ok);
    var fs = parseFloat(st.fontSize) || 13;
    var fam = st.fontFamily || 'sans-serif';
    var wt = st.fontWeight || '600';
    var padL = parseFloat(st.paddingLeft) || 0;
    var padR = parseFloat(st.paddingRight) || 0;
    if (!SPF_OK_MEAS) SPF_OK_MEAS = document.createElement('canvas').getContext('2d');
    SPF_OK_MEAS.font = wt + ' ' + fs + 'px ' + fam;
    var w = Math.max(SPF_OK_MEAS.measureText(String(T('fontOk'))).width,
                     SPF_OK_MEAS.measureText(String(T('fontApplied'))).width);
    // Width = wider label + both sides' CSS padding + 8px (4px extra breathing room per side, per user request
    // 'leave a little more space on the OK button'). Switching labels does not change width, but text no longer hugs the edge.
    var px = Math.ceil(w + padL + padR + 8);
    ok.style.minWidth = px + 'px';
    ok.style.width = '';
  } catch (eOW) {}
}
function spfOkFlash() {
  var ok = document.getElementById('spf_ok');
  if (!ok) return;
  spfOkFixWidth();
  ok.textContent = T('fontApplied');
  ok.classList.add('spf-ok-done');
  if (SPF_OK_TIMER) clearTimeout(SPF_OK_TIMER);
  SPF_OK_TIMER = setTimeout(function () {
    SPF_OK_TIMER = 0;
    var b = document.getElementById('spf_ok');
    if (b) { b.textContent = T('fontOk'); b.classList.remove('spf-ok-done'); }
  }, 1300);
}
function spfApply() {
  if (SPF_TAB === 'ui') {
    fontPrefSet({ ui: SPF_PICK.ui, uiWeight: SPF_PICK_W.ui, uiItalic: !!SPF_PICK_I.ui });
  } else if (SPF_TAB === 'log') {
    fontPrefSet({ log: SPF_PICK.log, logWeight: SPF_PICK_W.log, logItalic: !!SPF_PICK_I.log });
  } else {
    fontPrefSet({ num: SPF_PICK.num, numSize: SPF_PICK_SIZE,
                  numWeight: SPF_PICK_W.num, numItalic: !!SPF_PICK_I.num,
                  stone: SPF_PICK_STONE });
  }
  spfOkFlash();
}
function syncFontPane() {
  if (!SET_MODE) return;
  var f = fontCfg();
  spfSetSeg('spf_size', 'data-size', f.size);
  var c = SPF_COMMIT || {};
  // only fields whose committed value really changed reset the pending pick, so an
  // unsaved choice is not wiped by an unrelated patch / language refresh
  if (c.ui !== f.ui) SPF_PICK.ui = f.ui;
  if (c.uiWeight !== f.uiWeight) SPF_PICK_W.ui = f.uiWeight;
  if (c.uiItalic !== f.uiItalic) SPF_PICK_I.ui = !!f.uiItalic;
  if (c.log !== f.log) SPF_PICK.log = f.log;
  if (c.logWeight !== f.logWeight) SPF_PICK_W.log = f.logWeight;
  if (c.logItalic !== f.logItalic) SPF_PICK_I.log = !!f.logItalic;
  if (c.num !== f.num) SPF_PICK.num = f.num;
  if (c.numWeight !== f.numWeight) SPF_PICK_W.num = f.numWeight;
  if (c.numItalic !== f.numItalic) SPF_PICK_I.num = !!f.numItalic;
  if (c.numSize !== f.numSize) SPF_PICK_SIZE = f.numSize;
  if (c.stone !== f.stone) SPF_PICK_STONE = f.stone;
  SPF_COMMIT = { ui: f.ui, uiWeight: f.uiWeight, uiItalic: !!f.uiItalic,
                 log: f.log, logWeight: f.logWeight, logItalic: !!f.logItalic,
                 num: f.num, numWeight: f.numWeight, numItalic: !!f.numItalic,
                 numSize: f.numSize, stone: f.stone, size: f.size };
  [].forEach.call(document.querySelectorAll('#spf_tabs button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-tab') === SPF_TAB);
  });
  spfRenderList();
  spfFootSync();
}

function syncSetKeys() {
  if (!document.getElementById('setPane')) return;
  var cv = cardVis();
  [].forEach.call(document.querySelectorAll('#setPane .sp-tgl'), function (b) {
    b.classList.toggle('on', !!cv[b.getAttribute('data-card')]);
  });
  var lv = document.getElementById('spLangVal');
  if (lv) lv.textContent = (S.lang === 'en') ? '中' : 'EN';
  [].forEach.call(document.querySelectorAll('#setPane .sp-lang-opt'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-lang') === (S.lang === 'en' ? 'en' : 'zh'));
  });
}

function syncSetLabels() {
  var d = I18N[S.lang] || I18N.zh;
  function tx(id, v) { var e = document.getElementById(id); if (e && v != null) e.textContent = v; }
  tx('t_spColor', d.color);
  tx('t_spLang', d.lang);
  tx('t_spLangPage', d.setLang);
  tx('t_spEnginePage', d.engineNav || d.engine);
  tx('t_spDisplay', d.display);
  tx('t_spOther', d.other);
  tx('t_spEngine', d.engine);
  tx('t_spAnalysis', d.analysis);
  tx('t_spSetup', d.setup);
  // while the palette page is open the title reads Custom (same header, no second row)
  tx('t_spColorTtl', document.body.classList.contains('sp-custing') ? d.cpCustom : d.color);
  tx('t_spFont', d.font);
  tx('t_spFontTtl', d.fontTtl);
  tx('t_spAbout', d.spAbout);
  tx('t_spAboutTtl', d.spAboutTtl);
  if (document.body.classList.contains('sp-abouting')) { try { renderReviewAbout(); } catch (eRA) {} }
  tx('t_fontSize', d.fontSize);
  tx('t_fontSmall', d.fontSmall);
  tx('t_fontNormal', d.fontNormal);
  tx('t_fontLarge', d.fontLarge);
  tx('t_fontTabUi', d.fontTabUi);
  tx('t_fontTabLog', d.fontTabLog);
  tx('t_fontTabNum', d.fontTabNum);
  tx('t_fontNumSmall', d.fontNumS);
  tx('t_fontNumNormal', d.fontNumM);
  tx('t_fontNumLarge', d.fontNumL);
  tx('t_fontWeight', d.fontWeight);
  // Weight changed to 5 tier dots: the name no longer shows inside the button, use title / aria-label for tier names
  var wNames = {
    300: d.fontWLight, 400: d.fontWNormal, 500: d.fontWMedium,
    700: d.fontWBold, 900: d.fontWBlack
  };
  [].forEach.call(document.querySelectorAll('#spf_weight button'), function (b) {
    var nm = wNames[parseInt(b.getAttribute('data-weight'), 10)];
    if (nm) { b.title = nm; b.setAttribute('aria-label', nm); }
  });
  tx('spf_italic', d.fontItalic);
  tx('t_fontStoneReal', d.fontStoneReal);
  tx('t_fontStoneJade', d.fontStoneJade);
  tx('t_fontStoneFlat', d.fontStoneFlat);
  tx('spf_ok', d.fontOk);
  try { syncFontPane(); } catch (eFL) {}
  // the native window title follows the UI language too
  if (SET_MODE && HOST) { try { tellHost({ type: 'setTitle', txt: d.setWin }); } catch (eTT) {} }
  // 2026-10-31: the new "dynamic time" row (game section) - label + one-line explanation
  tx('t_spCards', d.spCards);
  // keep the sky-blue label colour in sync when the window opens / theme changes
  try { syncLabelAccent(); } catch (eLA2) {}
  tx('t_dynTime', d.dynTime);
  tx('t_dynTimeHint', d.dynTimeHint);
}

function buildCardMenu() {
  syncSetLabels();
  syncSetKeys();
  // NOTE: the main pages must never write the SETKEY patch - it is the settings window's
  // outbound channel, and a main-side write would clobber it before the boot-time apply.
}

function wireSetPane() {
  var lk = document.getElementById('sp_lang');
  if (lk) lk.onclick = function () { toggleLangNow(); };
  // ---- left navigation: theme / font / language / engine / display / other / about ----
  [].forEach.call(document.querySelectorAll('#setPane .sp-nav-item[data-page]'), function (b) {
    b.onclick = function () {
      var pg = b.getAttribute('data-page');
      if (pg === 'theme') setColorView(true);
      else if (pg === 'font') setFontView(true);
      else if (pg === 'about') setAboutView(true);
      else spShowPage(pg);
    };
  });

  var szBox = document.getElementById('spf_size');
  if (szBox) szBox.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    fontPrefSet({ size: b.getAttribute('data-size') });
  };
  var tabs = document.getElementById('spf_tabs');
  if (tabs) tabs.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    spfTabSet(b.getAttribute('data-tab'));
  };
  var list = document.getElementById('spf_list');
  if (list) list.onclick = function (e) {
    var b = e.target.closest('.spf-row'); if (!b) return;
    spfPick(b.getAttribute('data-v'));
  };
  // number size is a pending choice for the stone tab: preview only, OK commits
  var nsBox = document.getElementById('spf_numsize');
  if (nsBox) nsBox.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    SPF_PICK_SIZE = b.getAttribute('data-numsize');
    spfSetSeg('spf_numsize', 'data-numsize', SPF_PICK_SIZE);
    spfStonePaint();
  };
  // Weight slider: a thin line + 5 tier dots; clicking a dot or dragging picks the nearest tier
  var wBox = document.getElementById('spf_weight');
  if (wBox) {
    var wApply = function (b) {
      if (!b) return;
      var w = parseInt(b.getAttribute('data-weight'), 10) || FONT_WEIGHT_DEFAULT;
      if (SPF_PICK_W[SPF_TAB] === w) return;
      SPF_PICK_W[SPF_TAB] = w;
      spfRenderList(true);
      spfFootSync();
    };
    var wNearest = function (clientX) {
      var dots = [].slice.call(wBox.querySelectorAll('button'));
      var best = null, bestD = Infinity;
      var rect = wBox.getBoundingClientRect();
      var x = isFinite(clientX) ? clientX : rect.left + rect.width / 2;
      dots.forEach(function (b) {
        var br = b.getBoundingClientRect();
        var d = Math.abs((br.left + br.width / 2) - x);
        if (d < bestD) { bestD = d; best = b; }
      });
      return best;
    };
    wBox.onpointerdown = function (e) {
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      try { wBox.setPointerCapture(e.pointerId); } catch (er) {}
      wBox._drag = true;
      wApply(wNearest(e.clientX));
      e.preventDefault();
    };
    wBox.onpointermove = function (e) { if (wBox._drag) wApply(wNearest(e.clientX)); };
    var wEnd = function (e) {
      wBox._drag = false;
      try { wBox.releasePointerCapture(e.pointerId); } catch (er) {}
    };
    wBox.onpointerup = wEnd;
    wBox.onpointercancel = wEnd;
    wBox.onclick = function (e) {
      var b = e.target.closest('button');
      if (b) wApply(b);
    };
  }
  var itBtn = document.getElementById('spf_italic');
  if (itBtn) itBtn.onclick = function () {
    SPF_PICK_I[SPF_TAB] = !SPF_PICK_I[SPF_TAB];
    spfRenderList(true);
    spfFootSync();
  };
  // Realistic / Flat: a pending stone style, preview switches instantly
  var stBox = document.getElementById('spf_stonestyle');
  if (stBox) stBox.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    SPF_PICK_STONE = b.getAttribute('data-stone') || 'flat';
    if (STONE_KINDS.indexOf(SPF_PICK_STONE) < 0) SPF_PICK_STONE = 'flat';
    spfSetSeg('spf_stonestyle', 'data-stone', SPF_PICK_STONE);
    spfStonePaint();
  };
  var okBtn = document.getElementById('spf_ok');
  if (okBtn) okBtn.onclick = function () { spfApply(); };
  // no footer close key: the native title bar closes the window
  [].forEach.call(document.querySelectorAll('#setPane .sp-tgl'), function (b) {
    b.onclick = function () {
      var id = b.getAttribute('data-card');
      var cv = cardVis();
      cv[id] = cv[id] ? 0 : 1;
      save();            // rewired to setPatchWrite() in SET_MODE
      syncSetKeys();
    };
  });
  wireSetSetup();
}

// push the current S into the setup controls (settings window: embedded copy; main: dock card)
function setupCardEl() {
  // In Settings the Game card is split into Engine / Display pages; find controls uniformly from the Settings root node
  if (SET_MODE) return document.getElementById('setPane');
  return document.querySelector('.card[data-id="setup"]');
}
function syncSetSetup() {
  var sc = setupCardEl();
  if (!sc) return;
  function q(sel) { return sc.querySelector(sel); }
  [].forEach.call(sc.querySelectorAll('#seg_mode button'), function (b) {
    b.classList.toggle('on', b.getAttribute('data-mode') === S.mode);
  });
  [].forEach.call(sc.querySelectorAll('#seg_side button'), function (b) {
    var k = b.getAttribute('data-ai');
    var on = (k === 'b') ? !!S.aiB : !!S.aiW;
    b.classList.toggle('on', on);
    b.setAttribute('aria-pressed', on ? 'true' : 'false');
  });
  var nt = q('#num_turn'); if (nt) nt.value = String(+(S.turnMs / 1000).toFixed(3));
  var sr = q('#sel_rule'); if (sr) sr.value = String(+S.rule);
  var bt = q('#btn_bgThink');
  if (bt) { bt.classList.toggle('on', !!S.bgThink); bt.setAttribute('aria-pressed', S.bgThink ? 'true' : 'false'); }
  var dt = q('#btn_dynTime');
  if (dt) { var dOn = S.dynTime !== false; dt.classList.toggle('on', dOn); dt.setAttribute('aria-pressed', dOn ? 'true' : 'false'); }
  var cn = q('#chk_num'); if (cn) cn.checked = !!S.showNum;
  var cl = q('#chk_log'); if (cl) cl.checked = S.logOn !== false;
  var cc = q('#chk_code'); if (cc) cc.checked = S.codeOn !== false;
  var cco = q('#chk_coord'); if (cco) cco.checked = S.coordOn !== false;
  var cpv = q('#chk_preview'); if (cpv) cpv.checked = S.previewOn !== false;
  var cum = q('#chk_undoMark'); if (cum) cum.checked = S.undoMark !== false;
  function sel(id, v) { var e = q(id); if (e) e.value = String(v); }
  sel('#sel_cores', S.cores); sel('#sel_hash', S.hashMB);
  if (S.variant) sel('#sel_variant', S.variant);
  if (S.weights) sel('#sel_weights', S.weights);
  if (S.candRange !== undefined && S.candRange !== null) sel('#sel_candRange', S.candRange);
  sel('#sel_multiPv', S.nbest || 3);
  var md = +S.maxDepth || 0;
  try { selSyncCustom(q('#sel_maxDepth'), md, function (x) { return String(x); }); } catch (e1) {}
  var imd = q('#inp_maxDepth'); if (imd) imd.value = md ? String(md) : '';
  var mn = +S.maxNodes || 0;
  try { selSyncCustom(q('#sel_maxNodes'), mn, function (x) { return (x / 1000000) + 'M'; }); } catch (e2) {}
  var imn = q('#inp_maxNodes'); if (imn) imn.value = mn ? String(+(mn / 1000000).toFixed(1)) : '';
}

// self-contained wiring for the embedded setup card: mutate S -> save (patch + merge)
function wireSetSetup() {
  var sc = setupCardEl();
  if (!sc) return;
  function q(sel) { return sc.querySelector(sel); }
  var segM = q('#seg_mode');
  if (segM) segM.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    S.mode = b.getAttribute('data-mode');
    if (S.mode === 'endgame') { S.egLocked = false; S.egBase = null; }
    save(); syncSetSetup();
  };
  var segS = q('#seg_side');
  if (segS) segS.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    var k = b.getAttribute('data-ai'); if (!k) return;
    var bOn = (k === 'b') ? !S.aiB : S.aiB;
    var wOn = (k === 'w') ? !S.aiW : S.aiW;
    setAiSides(bOn, wOn);
    if (S.mode !== 'pve') S.mode = 'pve';
    save(); syncSetSetup();
  };
  var nt = q('#num_turn');
  if (nt) nt.onchange = function () {
    var secs = Math.round((+nt.value || 2) * 1000) / 1000;
    secs = Math.max(0.2, Math.min(300, secs));
    S.turnMs = Math.round(secs * 1000);
    nt.value = String(secs);
    save();
  };
  var sr = q('#sel_rule');
  if (sr) sr.onchange = function () {
    S.rule = +sr.value;
    try { saveRuleGlobal(S.rule); } catch (eR) {}
    save();
  };
  var bt = q('#btn_bgThink');
  if (bt) bt.onclick = function () { S.bgThink = !S.bgThink; save(); syncSetSetup(); };
  var dtb = q('#btn_dynTime');
  if (dtb) dtb.onclick = function () { S.dynTime = (S.dynTime === false); save(); setPatchWrite(); syncSetSetup(); };
  var cr = q('#sel_cores');
  if (cr) cr.onchange = function () {
    S.cores = Math.max(MIN_THREADS, +cr.value | 0);
    try { enginePrefSet(S.cores, S.hashMB); } catch (e1) {}
    save();
  };
  var sh = q('#sel_hash');
  if (sh) sh.onchange = function () {
    S.hashMB = +sh.value;
    try { enginePrefSet(S.cores, S.hashMB); } catch (e2) {}
    save();
  };
  var sv = q('#sel_variant');
  if (sv) sv.onchange = function () { S.variant = sv.value || ''; try { variantPrefSet(S.variant); } catch (e3) {} save(); };
  var sw = q('#sel_weights');
  if (sw) sw.onchange = function () {
    if (sw.value !== 'nnue' && sw.value !== 'classic') return;
    S.weights = sw.value;
    try { weightsPrefSet(S.weights); } catch (e4) {}
    save();
  };
  var scr = q('#sel_candRange');
  if (scr) scr.onchange = function () { S.candRange = +scr.value; save(); };
  var mp = q('#sel_multiPv');
  if (mp) mp.onchange = function () { S.nbest = Math.max(1, Math.min(8, Math.round(+mp.value || 3))); save(); syncSetSetup(); };
  var sMd = q('#sel_maxDepth'), iMd = q('#inp_maxDepth');
  if (sMd) sMd.onchange = function () {
    S.maxDepth = +sMd.value | 0;
    if (iMd) iMd.value = S.maxDepth ? String(S.maxDepth) : '';
    save();
  };
  if (iMd) iMd.onchange = iMd.onblur = function () {
    var raw = String(iMd.value || '').trim(), v;
    if (raw === '' || raw === '0') v = 0;
    else {
      v = parseInt(raw, 10);
      if (!isFinite(v)) v = 72;
      if (v > 0 && v < 4) v = 4;
      if (v > 128) v = 128;
    }
    iMd.value = v ? String(v) : '';
    S.maxDepth = v;
    try { selSyncCustom(sMd, v, function (x) { return String(x); }); } catch (e5) {}
    save();
  };
  var sMn = q('#sel_maxNodes'), iMn = q('#inp_maxNodes');
  if (sMn) sMn.onchange = function () {
    S.maxNodes = +sMn.value | 0;
    if (iMn) iMn.value = S.maxNodes ? String(+(S.maxNodes / 1000000).toFixed(1)) : '';
    save();
  };
  if (iMn) iMn.onchange = iMn.onblur = function () {
    var raw = String(iMn.value || '').trim(), m;
    if (raw === '' || raw === '0') m = 0;
    else {
      m = parseFloat(raw);
      if (!isFinite(m) || m <= 0) m = 0.1;
      if (m > 4096) m = 4096;
      m = Math.round(m * 10) / 10;
    }
    iMn.value = m ? String(m) : '';
    S.maxNodes = Math.round(m * 1000000);
    try { selSyncCustom(sMn, S.maxNodes, function (x) { return (x / 1000000) + 'M'; }); } catch (e6) {}
    save();
  };
  var cn = q('#chk_num');
  if (cn) cn.onchange = function () { S.showNum = !!cn.checked; save(); };
  var cl = q('#chk_log');
  if (cl) cl.onchange = function () { S.logOn = !!cl.checked; save(); };
  var cc = q('#chk_code');
  if (cc) cc.onchange = function () { S.codeOn = !!cc.checked; save(); };
  var cco = q('#chk_coord');
  if (cco) cco.onchange = function () { S.coordOn = !!cco.checked; save(); };
  var cpv = q('#chk_preview');
  if (cpv) cpv.onchange = function () { S.previewOn = !!cpv.checked; save(); };
  var cum = q('#chk_undoMark');
  if (cum) cum.onchange = function () { S.undoMark = !!cum.checked; save(); };
}

// Review-edition Settings window: keeps the main Settings window's look, but drops the Game and Window-Card-Display sections,
// plus Show Move Numbers (review uses the Move # switch instead, so no separate 'remove numbers' entry is needed).
function applyRvaSetMode() {
  var setup = document.getElementById('setPane') || document.querySelector('.card[data-id="setup"]');
  if (setup) {
    var gs = setup.querySelector('.sec[data-sec="game"]');
    if (gs) gs.style.display = 'none';
  }
  try { document.title = 'Meter Gomoku Review - Settings'; } catch (e) {}
}

function bootSet() {
  document.body.classList.add('setwin');
  document.title = 'Meter Gomoku - Settings';
  grab();                       // els table - the setup card wiring goes through it too
  if (!G.board) G.board = newBoard();   // applyTheme() -> paint() needs a board even here
  try {
    var st = JSON.parse(localStorage.getItem(settingsKey()) || 'null');
    if (st && typeof st === 'object') {
      for (var k in st) if (st[k] !== undefined) S[k] = st[k];
    }
  } catch (e0) {}
  document.body.setAttribute('data-theme', themeKey());
  try { applyColorVars(S.cssVars); } catch (e1) {}

  applyFontVars();
  buildSetPane();
  wireSetPane();
  try { applyFontPrefs(); } catch (eFontSet) {}
  try { spfLoadLocalFonts(); } catch (eFontList) {}
  try { buildSelects(); } catch (eS0) {}   // fill the engine selects (no host relay here)
  try { wireColors(); } catch (e3) {}
  // from now on every "save" in this page is the narrow patch + owned-field merge
  save = function () { setPatchWrite(); };
  try {
    var pt = JSON.parse(localStorage.getItem(SETKEY) || 'null');
    if (pt) setPatchApply(pt, true);
  } catch (e2) {}
  // the palette migration must run AFTER the boot patch is applied, otherwise the stale patch
  // would write the old (harsher) colours straight back over it
  try { cpMigrateThemes(); } catch (eMig2) {}
  // 2026-10-31 (user): background pondering is OFF by default - it keeps the engine busy while
  // the human thinks, and a real ask that arrives meanwhile gets queued behind it. The flag is
  // applied once so a user who explicitly turns it on in Settings keeps that choice.
  if (!migFlag('bgThinkOffDefault')) { S.bgThink = false; try { setPatchWrite(); } catch (eBT0) {} }
  // 2026-10-31 (user): realistic stones are the default look. Applied once, so a user who picks
  // flat or jade afterwards keeps that choice. (The jade set stays available in the same row.)
  if (!migFlag('stoneRealDefault')) {
    try {
      var uf = fontCfg(); uf.stone = 'real'; S.uiFont = uf;
      applyFontVars();
      setPatchWrite();
    } catch (eJS) {}
  }
  try { applyLang(); } catch (e4) {}
  syncSetLabels();
  syncSetKeys();
  syncSetSetup();
  if (RVA_MODE) { try { applyRvaSetMode(); } catch (eRvaSet) {} }
  // Settings prewarms at boot, so its very first state is a snapshot taken
  // before the main window finished booting (mode / AI sides / card visibility can be one
  // step stale). Broadcasting it made the main window jump back to pve a second after launch
  // (and could re-show cards the first-run migration had just hidden). The main window is
  // the master for play state: it pushes mainSync whenever it saves, so only real user edits
  // in this window should ever be broadcast - never the boot snapshot.
  if (HOST) {
    try {
      window.chrome.webview.addEventListener('message', function (ev) {
        var m = ev.data; if (!m || !m.type) return;
        if (m.type === 'setSync') { try { setPatchApply(m.patch || null, true); } catch (eS1) {} return; }
        if (m.type === 'mainSync') {    // the main window changed something: follow it
          try { setPatchApply(m.patch || null, true); } catch (eS2) {} return;
        }
        if (m.type === 'host') {          // engine handshake: fills the threads/hash option lists
          G.host = { cpu: m.cpu || 4, threadsDefault: m.threadsDefault || 2, threadsMax: m.threadsMax || 3,
                     memMB: m.memMB || 0, native: !!m.native,
                     userThreads: m.userThreads | 0, userHashMB: m.userHashMB | 0,
                     physCores: m.physCores || 0, memAvailMB: m.memAvailMB || 0,
                     cpuName: m.cpuName || '', variant: m.variant || '' };
          if (typeof m.avx2 === 'boolean') {
            G.host.sse = !!m.sse; G.host.avx2 = !!m.avx2; G.host.avx512 = !!m.avx512;
            G.host.avx512vnni = !!m.avx512vnni; G.host.avxvnni = !!m.avxvnni;
          }
          G.host.variantBench = m.variantBench || '';
          try { buildSelects(); } catch (eH1) {}
          try { syncSetSetup(); } catch (eH2) {}
          return;
        }
        if (m.type === 'sysInfo') { G.sysInfo = m; try { renderSysInfo(); } catch (eH3) {} return; }
        if (m.type === 'sysMem') {
          if (G.sysInfo) {
            G.sysInfo.memTotalMB = m.memTotalMB | 0;
            G.sysInfo.memAvailMB = m.memAvailMB | 0;
            G.sysInfo.memLoad = m.memLoad | 0;
          }
          try { renderSysInfo(); renderHashInfo(); } catch (eH4) {}
          return;
        }
      });
      // Remove the boot mask first, then notify the host ready: the Settings page is hidden while prewarmed,
      // so the first frame shown when the user opens it is the final UI (no flash of a Settings-logo splash).
      try { var b = document.querySelector('#boot'); if (b && b.parentNode) b.parentNode.removeChild(b); } catch (e5) {}
      window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
    } catch (eH) {}
  }
}

function toggleLangNow() {
  S.lang = (S.lang === 'zh') ? 'en' : 'zh';
  save();
  applyLang();
  if (SET_MODE) { syncSetLabels(); syncSetKeys(); try { syncSetSetup(); } catch (eL1) {} return; }
  refreshUI();
}

function cardOrderBySelect(id) {
  var card = document.querySelector('.card[data-id="' + id + '"]');
  if (!card || card.hidden || !card.parentNode) return;
  // In link mode cards opened from Settings land in the left dock as well; in a narrow window
  // they join the single (remembered) side so the board stays usable.
  var target = card.parentNode;
  if (linkSessionOn() && els.dockL) target = els.dockL;
  else if (isCompactLayout() && els.dockL) target = dockBySide(LAY_SIDE);
  target.appendChild(card);
}

function syncPinKeys() {
  [].forEach.call(document.querySelectorAll('.card'), function (c) {
    var pk = c.querySelector('.card-h .pinkey');
    if (pk) pinKeySync(pk, c.getAttribute('data-id'));
  });
}

function toggleCardFromMenu(id) {
  var v = cardVis();
  var opening = !v[id];
  v[id] = opening ? 1 : 0;
  if (!opening) { delete CARD_PIN[id]; savePins(); }
  save();
  // No auto-close between setup and analysis any more: the setup card lives in the settings
  // window unless it was explicitly pinned, so a pinned card must survive other toggles.
  applyCardVis();
  if (opening) cardOrderBySelect(id);
  syncPinKeys();
  persistLayout();
  layoutBoard();
}

function pinKeySync(pk, id) {
  if (!pk) return;
  if (CARD_PIN[id]) {
    pk.textContent = '\u2715';
    pk.title = T('pinCloseTtl');
  } else {
    pk.textContent = T('pinFix');
    pk.title = T('pinFixTtl');
  }
}
function wireCards() {

  if (els.btn_set) {
    els.btn_set.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };
  }
  if (els.btn_settings) {
    els.btn_settings.onclick = function (e) { e.stopPropagation(); openSettingsWindow(); };
  }
}

function anaTierOf(i) { return Math.min(ANA_PAL.length - 1, i); }
function pvText(line) {
  if (!line || !line.length) return '';
  return line.slice(1, 9).map(function (p) { return coordName(p[0], p[1]); }).join(' ');
}

function anaMark(btn) {
  [els.btn_an_bal, els.btn_an_defend].forEach(function (b) {
    if (b) b.classList.toggle('on', !!btn && b === btn);
  });
  anaCalcUI();
}

// The card key mirrors the board key: it is a toggle for the continuous live analysis, so its
// label and on-state follow LIVE_AN only (never the old one-shot calc state).
function anaCalcUI() {
  if (!els.btn_an_calc) return;
  var liveOn = !!(typeof LIVE_AN !== 'undefined' && LIVE_AN && LIVE_AN.on);
  var ban = aiVsAi();
  els.btn_an_calc.disabled = ban;
  els.btn_an_calc.title = ban ? T('liveAnaBan') : '';
  els.btn_an_calc.classList.toggle('on', liveOn);
  els.btn_an_calc.textContent = liveOn ? T('liveAnaStop') : T('anCalc');
  if (els.btn_an_defend) {
    var busy = !!G.ana.busy;
    els.btn_an_defend.textContent = (busy && G.ana.kind === 'defend') ? T('anStopScan') : T('anDefend');
  }
}

var ANA_DIRS = [[1, 0], [0, 1], [1, 1], [1, -1]];
function anaLineScore(cnt, open) {
  if (cnt >= 5) return 100000;
  if (cnt === 4) return open >= 2 ? 10000 : (open === 1 ? 1200 : 0);
  if (cnt === 3) return open >= 2 ? 1500 : (open === 1 ? 150 : 0);
  if (cnt === 2) return open >= 2 ? 120 : (open === 1 ? 20 : 0);
  return open >= 2 ? 15 : (open === 1 ? 3 : 0);
}

function cellLines(board, x, y, c) {
  var SZ = board.length, out = [];
  for (var d = 0; d < 4; d++) {
    var dx = ANA_DIRS[d][0], dy = ANA_DIRS[d][1], cnt = 1, open = 0;
    for (var s = -1; s <= 1; s += 2) {
      var i = 1;
      for (;;) {
        var px = x + dx * i * s, py = y + dy * i * s;
        if (px < 0 || py < 0 || px >= SZ || py >= SZ) break;
        var v = board[py][px];
        if (v === c) { cnt++; i++; continue; }
        if (v === 0) open++;
        break;
      }
    }
    out.push({ cnt: cnt, open: open });
  }
  return out;
}
function cellScore(board, x, y, c) {
  var total = 0;
  cellLines(board, x, y, c).forEach(function (l) { total += anaLineScore(l.cnt, l.open); });
  return total;
}
// Analysis messages go to the engine dashboard log: the card's own text box is gone, so this is
// the only sink. Progress lines that tick faster than a couple of seconds (live analysis, the
// defence scan) pass quietLog so they never flood the 60-line log.
function renderAna(msg, quietLog) {
  if (!msg || quietLog) return;
  engMsgAdd(msg);
}

function anaReset() {
  G.ana.gen++;
  balAbort();
  anaLiveStop();
  defLiveStop();
  G.ana.defCells = null;
  PV_HOVER = null;
  PV_PREVIEW = null;
  setPvLine([]);
  if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
  G.ana.defWinUntil = 0; G.ana.defRefining = false;
  if (G.ana.deferTmr) { clearTimeout(G.ana.deferTmr); G.ana.deferTmr = null; }
  G.ana.busy = false; G.ana.kind = '';
  G.ana.marks = []; G.ana.rows = [];
  G.ana.autoDefend = false;
  rtClear();
  anaMark(null);
  renderAna(T('anIdle'), true);
}

var ANA_LIVE = { handle: null };
function anaLiveStop() {
  if (ANA_LIVE.handle) { try { ANA_LIVE.handle.stop(); } catch (e) {} ANA_LIVE.handle = null; }
}
// ---- analysis features: multi-point / balance / defend scan share one live lane ----
function anaLiveRun(kind, topN, tagKey) {
  var gen = G.ana.gen, mvN = G.moves.length;
  var side = curColor(), t0 = Date.now(), lastUi = 0, lastPaint = 0;
  var ended = false;
  var lastSeen = Date.now(), wdRetries = 0, wd = null;
  var h = LocalAI.live({
    board: G.board, moveList: [], matchMs: 600000, turnMs: 3600000, timeUsedMs: 0,
    topN: topN, rule: engineRule(), cid: 'calc-' + kind + '-' + mvN, lane: 'main', side: side,
    liveId: LocalAI.nextLiveId(), tag: T(tagKey),
  }, function (res) {
    lastSeen = Date.now();
    if (gen !== G.ana.gen || G.moves.length !== mvN) return;
    var cs = ((res && res.candidates) || []).filter(function (c) {
      return c && c.x >= 0 && c.y >= 0 && !(G.board[c.y] && G.board[c.y][c.x]);
    });
    if (!cs.length) return;
    var depth = (res && res.depth) || cs[0].depth || 0;
    if (kind === 'calc') {
      var c0 = cs[0];
      G.lastStat = { x: c0.x, y: c0.y, depth: depth, eval: c0.eval, speed: res.speed || 0,
                     nodes: res.nodes || 0, timeMs: null, line: c0.line || [], side: side };
      G.ana.marks = [{ live: true, x: c0.x, y: c0.y, wr: c0.winrate, ev: fmtEval(c0.eval),
                       rank: 0, depth: depth }];
      G.ana.rows = [{ i: 0, badge: '1', coord: coordName(c0.x, c0.y),
                      eval: fmtEval(c0.eval), pv: pvText(c0.line) }];
      setPvLine(c0.line || [], side);
      rtSet([c0], side);
    } else {
      G.ana.marks = []; G.ana.rows = [];
      cs.slice(0, topN).forEach(function (c, i) {
        G.ana.marks.push({ x: c.x, y: c.y, badge: String(i + 1), label: fmtEval(c.eval),
                           tier: anaTierOf(i), inline: true });
        G.ana.rows.push({ i: i, badge: String(i + 1), coord: coordName(c.x, c.y),
                          eval: fmtEval(c.eval), pv: pvText(c.line) });
      });
      setPvLine((cs[0] && cs[0].line) || [], side);
      rtSet(cs.slice(0, topN), side);
    }
    var now = Date.now();
    if (now - lastUi >= 600) {
      lastUi = now;
      if (depth) els.st_depth.textContent = String(depth);
      if (cs[0].eval != null && String(cs[0].eval) !== '') dashEvalSet(cs[0].eval, side);
      els.st_speed.textContent = fmtSpeed(res.speed || 0);
      els.st_nodes.textContent = fmtNodes(res.nodes || 0);
      els.st_time.textContent = ((now - t0) / 1000).toFixed(1) + ' s';
      renderAna(T(kind === 'calc' ? 'anCalcRun' : 'anNbestRun').replace('{d}', String(depth || 0)));
    }
    if (now - lastPaint >= 260) { lastPaint = now; paint(); }
  }, function (ev) {
    ended = true;
    clearInterval(wd);
    if (gen !== G.ana.gen) return;
    ANA_LIVE.handle = null;
    if (ev && ev.busy) {
      setTimeout(function () {
        if (gen === G.ana.gen && G.ana.busy) anaLiveRun(kind, topN, tagKey);
      }, 420);
      return;
    }
    G.ana.busy = false;
    anaMark(null);
    if (ev && ev.error) renderAna(T('offline'));
    paint();
  });
  if (!ended && gen === G.ana.gen) ANA_LIVE.handle = h;

  // Clicked but no analysis - page-side self-heal: while a live task runs, the host pushes a parsed-snapshot frame every 333 ms.
  // If there is no tick at all for 6 s (command swallowed / task never started), proactively stop and re-run,
  // at most 2 times; if still unresponsive show 'Engine not responding' explicitly instead of leaving the button on 'Searching' forever.
  wd = setInterval(function () {
    if (ended || gen !== G.ana.gen || G.moves.length !== mvN) { clearInterval(wd); return; }
    if (Date.now() - lastSeen <= 6000) return;
    lastSeen = Date.now();
    if (wdRetries >= 2) {
      clearInterval(wd);
      try { h.stop(); } catch (e) {}
      ended = true;
      if (gen === G.ana.gen) { G.ana.busy = false; anaMark(null); renderAna(T('offline')); paint(); }
      return;
    }
    wdRetries++;
    try { h.stop(); } catch (e) {}
    if (gen === G.ana.gen && G.moves.length === mvN) {
      G.ana.busy = true;          // The stop's onEnd clears it; set the flag before re-running
      setTimeout(function () {
        if (gen === G.ana.gen && G.moves.length === mvN && G.ana.busy) anaLiveRun(kind, topN, tagKey);
      }, 600);
    }
  }, 1000);
}

function anaDeferClear() {
  if (G.ana.deferTmr) clearTimeout(G.ana.deferTmr);
  var gen = G.ana.gen;
  G.ana.deferTmr = setTimeout(function () {
    G.ana.deferTmr = null;
    if (G.ana.busy || gen !== G.ana.gen) return;
    G.ana.marks = []; G.ana.rows = [];
    rtClear();
    if (!G.ana.kind) anaMark(null);
    if (!G.ana.busy) renderAna(T('anIdle'), true);
    paint();
  }, 1000);
}
function anaGuard(minStones) {
  if (RV_MODE || G.review) return false;
  bgThinkYield();
  if (LIVE_AN.on) liveAnaToggle();
  if (G.ana.deferTmr) { clearTimeout(G.ana.deferTmr); G.ana.deferTmr = null; }
  if (G.ana.busy) { toast(T('anRunning')); return false; }
  if (G.moves.length < (minStones || 0)) { renderAna(T('anEmpty')); return false; }
  return true;
}
function anaIp() { return Math.max(1, Math.min(8, Math.round(+S.nbest || 3))); }

async function anaCalc() {
  if (!anaGuard(0)) return;
  aiStandDown();
  ++G.ana.gen;
  G.ana.busy = true; G.ana.kind = 'calc';
  G.ana.marks = []; G.ana.rows = [];
  setPvLine([]);
  anaMark(els.btn_an_calc);
  renderAna(T('anCalcRun').replace('{d}', '0'));
  anaLiveRun('calc', 1, 'tagCalc');
}

var DEF_LIVE = { handle: null, gen: 0 };
function defLiveStop() {
  DEF_LIVE.gen++;
  if (DEF_LIVE.handle) { try { DEF_LIVE.handle.stop(); } catch (e) {} DEF_LIVE.handle = null; }
}
/* Scan analysis (engine-native YXSEARCHDEFEND, multiPV = all empty points): each point's percentage = the win rate for the **side currently to move** playing there (Black when Black to move, White when White to move). So the ring size is **fixed**, and only colour + opacity express the level: highest tier = the existing Blue -> Sea Blue -> Light Sky Blue -> White Blue, with the relative baseline being **this frame's highest win rate**; opacity drops per tier, but the lowest tier still keeps 75% (= only -25%, never fading to invisible). */
var DEF_RAMP = [
  { at: 0.92, h: 214, s: 72, l: 52, a: 1.00, fill: 0.34, txt: '#ffffff' },  /* Blue */
  { at: 0.78, h: 202, s: 84, l: 45, a: 0.92, fill: 0.25, txt: '#ffffff' },  /* Sea blue */
  { at: 0.58, h: 199, s: 82, l: 60, a: 0.84, fill: 0.15, txt: '#17476f' },  /* Light sky blue */
  { at: 0.00, h: 205, s: 88, l: 78, a: 0.75, fill: 0.09, txt: '#1f5b8f' }   /* White-blue */
];
function defendStyle(pct, maxPct) {
  var m = (typeof maxPct === 'number' && maxPct > 0) ? maxPct : 100;
  var r = Math.max(0, Math.min(1, (pct || 0) / m));
  for (var i = 0; i < DEF_RAMP.length; i++) if (r >= DEF_RAMP[i].at) return DEF_RAMP[i];
  return DEF_RAMP[DEF_RAMP.length - 1];
}
function defendColor(pct, maxPct) {
  var st = defendStyle(pct, maxPct);
  return 'hsl(' + st.h + ',' + st.s + '%,' + st.l + '%)';
}
function anaDefendStop() {
  if (G.ana.kind !== 'defend') return;
  defLiveStop();
  G.ana.busy = false; G.ana.kind = '';
  G.ana.autoDefend = false;
  anaMark(null);
  var n = (G.ana.defCells || []).length;
  renderAna(n ? T('anScanFrozen').replace('{c}', String(n)) : T('anIdle'));
  paint();
}
function anaDefend(renew) {
  if (!anaGuard(1)) return;
  anaSolo('scan');
  aiStandDown();
  defLiveStop();
  var gen = ++G.ana.gen;
  var mvN = G.moves.length, t0 = Date.now(), lastUi = 0, lastPaint = 0, lastAna = 0;

  G.ana.busy = true; G.ana.kind = 'defend';
  G.ana.autoDefend = true;
  G.ana.marks = []; G.ana.rows = []; G.ana.defCells = null;
  setPvLine([]);
  anaMark(els.btn_an_defend);
  renderAna(T('anScanRun').replace('{d}', '0').replace('{c}', '0'));
  paint();

  var ended = false;
  var h = LocalAI.live({
    board: G.board, moveList: [], matchMs: 600000, turnMs: 3600000, timeUsedMs: 0,
    topN: 1, rule: engineRule(), cid: 'scan-' + mvN, lane: 'main', side: curColor(),
    liveId: LocalAI.nextLiveId(), tag: T('tagDefend'), scan: true
  }, function (res) {
    if (gen !== G.ana.gen || G.moves.length !== mvN) return;
    var cs = ((res && res.candidates) || []).filter(function (c) {
      return c && c.x >= 0 && c.y >= 0 && !(G.board[c.y] && G.board[c.y][c.x]);
    });
    if (!cs.length) return;
    var seen = {}, cells = [];
    cs.forEach(function (c) {
      var pct = Math.round((typeof c.winrate === 'number' ? c.winrate : 0.5) * 100);
      pct = Math.max(0, Math.min(100, pct));
      var k = c.x + ',' + c.y;
      if (seen[k] != null) {
        var old = cells[seen[k]];
        if (pct > old.pct) { old.pct = pct; old.wr = c.winrate; old.evalTxt = c.eval || old.evalTxt; }
        return;
      }
      seen[k] = cells.length;
      cells.push({ x: c.x, y: c.y, pct: pct,
                   wr: (typeof c.winrate === 'number') ? c.winrate : null,
                   evalTxt: c.eval || '', depth: c.depth || 0,
                   line: (c.line && c.line.length) ? c.line : [[c.x, c.y]] });
    });
    cells.sort(function (a, b) {
      var d = (b.wr == null ? b.pct / 100 : b.wr) - (a.wr == null ? a.pct / 100 : a.wr);
      if (Math.abs(d) > 1e-9) return d;
      return evalNum(b.evalTxt) - evalNum(a.evalTxt);
    });
    /* No UI-side cap: the candidate set is exactly what the engine returned under
       INFO CAUTION_FACTOR (3 = square3_line4: 7x7 box + 4 cells along each of 8 dirs).
       Slicing here would silently drop engine candidates and break the YixinBoard range. */
    cells.forEach(function (c, i) { c.rank = i + 1; });
    renderDefendMarks(cells);

    var depth = (res && res.depth) || (cells[0] && cells[0].depth) || 0;
    var now = Date.now();
    if (now - lastUi >= 280) {
      lastUi = now;
      if (depth) els.st_depth.textContent = String(depth);
      els.st_speed.textContent = fmtSpeed(res.speed || 0);
      els.st_nodes.textContent = fmtNodes(res.nodes || 0);
      els.st_time.textContent = ((now - t0) / 1000).toFixed(1) + ' s';
      /* Scan scores are from the side-to-move's viewpoint, not the opponent's after inserting a PASS */
      if (cells[0] && cells[0].evalTxt) dashEvalSet(cells[0].evalTxt, curColor());
      els.st_best.textContent = cells[0] ? coordName(cells[0].x, cells[0].y) : '-';
    }
    if (now - lastAna >= 1000) {
      lastAna = now;
      renderAna(T('anScanRun').replace('{d}', String(depth || 0)).replace('{c}', String(cells.length)), true);
    }
    if (now - lastPaint >= 320) { lastPaint = now; paint(); }
  }, function (ev) {
    ended = true;
    if (gen !== G.ana.gen) return;
    DEF_LIVE.handle = null;
    if (ev && ev.busy) {
      setTimeout(function () {
        if (gen === G.ana.gen && G.ana.busy && G.ana.kind === 'defend') {
          G.ana.busy = false; G.ana.kind = '';
          anaDefend();
        }
      }, 500);
      return;
    }
    if (!G.ana.busy || G.ana.kind !== 'defend') return;
    G.ana.busy = false; G.ana.kind = ''; G.ana.autoDefend = false;
    anaMark(null);
    renderAna(ev && ev.error ? T('offline')
      : T('anScanFrozen').replace('{c}', String((G.ana.defCells || []).length)));
    paint();
  });
  if (!ended && gen === G.ana.gen) DEF_LIVE.handle = h;
}

function renderDefendMarks(cells) {
  G.ana.defCells = cells;
  G.ana.marks = [];
  var maxPct = cells.length ? cells[0].pct : 0;   /* cells already sorted by descending win rate */
  G.ana.rows = cells.map(function (c, i) {
    return { i: i, badge: String(i + 1),
             coord: coordName(c.x, c.y), eval: (c.evalTxt || '–'),
             pct: c.pct, wr: c.wr,
             line: c.line, side: curColor() };
  });
  /* Scan squares and routes share a source: route count = square count (varies with candidate count), updated in place as the scan progresses */
  rtSetScan(cells, curColor());
}

/* Scan-square colour ramp: the same continuous ramp as the web calculator site/calc/app.js, but cyan nudged slightly toward green. Non-best: pink (disadvantage) -> orange -> yellow-green (balanced) -> green (advantage, max 140 degrees); only the unique rank-1 best point uses a greenish cyan at 168 degrees, so there is never a second cyan square. 2026-11-05: disadvantage red was too harsh - the worst end is changed to a 'lighter, more transparent, low-saturation' pink (hue 345 / sat 46 / lightness 72, alpha 0.40), returning to the original yellow-green toward balance. */
var SCAN_TILE_SIDE = 0.92 * 0.8;   /* 0.736 x grid gap: scaled to 0.8 of the original 0.92 */
function scanTileP(c) {
  if (c && typeof c.wr === 'number') return Math.max(0, Math.min(1, c.wr));
  if (c && typeof c.pct === 'number') return Math.max(0, Math.min(1, c.pct / 100));
  return 0.5;
}
function scanTileColor(p, dark) {
  if (p <= 0.5) {
    var t = Math.max(0, Math.min(1, p / 0.5));   /* 0 = worst -> 1 = balanced */
    return {
      h: (345 + 95 * t) % 360,                   /* Pink -> orange -> yellow-green (hue shifted toward pink) */
      s: 46 + 42 * t,                            /* Low saturation at the pink end */
      l: (dark ? 58 : 72) - 14 * t,              /* Brighter at the pink end */
      a: 0.40 + 0.46 * t                         /* More transparent at the pink end (0.40), back to 0.86 at the balanced end */
    };
  }
  var dev = Math.min(1, Math.abs(p - 0.5) * 2);
  return {
    h: p <= 0.68 ? 80 + ((p - 0.5) / 0.18) * 60 : 140,   /* Green: at most 140 degrees, cyan reserved for the unique best point */
    s: 36 + 52 * dev,
    l: dark ? 44 : 58,
    a: 0.86
  };
}
function tileFontFit(ctx, txt, maxW, want, min) {
  var fs = want;
  ctx.font = '700 ' + fs + 'px "Segoe UI",system-ui,sans-serif';
  while (fs > min && ctx.measureText(txt).width > maxW) {
    fs -= 0.5;
    ctx.font = '700 ' + fs + 'px "Segoe UI",system-ui,sans-serif';
  }
  return fs;
}

function defendAlpha(col, a) {
  return String(col).replace(/^hsl\((.*)\)$/, 'hsla($1,' + a.toFixed(2) + ')');
}
/* Scan squares (web-calculator look): solid colour squares + continuous ramp; upper 3/5 shows win rate (72.4%), lower 2/5 shows score (+318 / M5), font auto-shrinks to stay inside the square. */
function drawDefendMarks(ctx, cells, pad, gap) {
  var side = Math.max(10, gap * SCAN_TILE_SIDE);
  var half = side / 2;
  var dark = document.body.getAttribute('data-theme') === 'dark';
  ctx.save();
  ctx.textAlign = 'center'; ctx.textBaseline = 'middle'; ctx.lineJoin = 'round';
  cells.forEach(function (c, idx) {
    var px = pad + c.x * gap, py = pad + c.y * gap;
    var p = scanTileP(c);
    var best = (idx === 0);
    var col = scanTileColor(p, dark);
    var hue = best ? 168 : col.h;
    var sat = best ? 74 : col.s;
    var l = best ? (dark ? 44 : 58) : col.l;
    /* More solid fill (user: squares must be more visible): best 0.96 / advantage 0.86 / disadvantage pink 0.40; the disadvantage end is more transparent than the advantage end, so pink squares are never the most eye-catching element. */
    var alpha = best ? 0.96 : col.a;
    var fill = 'hsla(' + hue.toFixed(1) + ',' + sat.toFixed(1) + '%,' + l.toFixed(1) + '%,' + alpha.toFixed(2) + ')';
    var stroke = 'hsl(' + hue.toFixed(1) + ',' + Math.max(sat, 45).toFixed(1) + '%,' + (dark ? 30 : 36) + '%)';
    ctx.beginPath(); ctx.rect(px - half, py - half, side, side);
    ctx.fillStyle = fill; ctx.fill();
    ctx.lineWidth = Math.max(1, gap * 0.028);
    ctx.strokeStyle = stroke; ctx.stroke();

    /* Dark themes have a dark background: use light text + dark stroke uniformly; light themes pick dark/light text by square lightness. */
    var inkWhite = dark || l < 52;
    var ink = inkWhite ? '#f5fbff' : '#0b1a14';
    var halo = inkWhite ? 'rgba(10,20,32,.62)' : 'rgba(255,255,255,.82)';
    /* Upper 3/5: win rate (one decimal); lower 2/5: score (raw EVAL, M = forced win) */
    var top = (Math.round(p * 1000) / 10).toFixed(1) + '%';
    var bot = (c.evalTxt && c.evalTxt !== '') ? String(c.evalTxt) : '–';
    var topY = py - side * 0.2;
    var botY = py + side * 0.3;
    var topFs = tileFontFit(ctx, top, side * 0.94, side * 0.374, Math.max(5, side * 0.15));
    ctx.font = '700 ' + topFs + 'px "Segoe UI",system-ui,sans-serif';
    ctx.lineWidth = Math.max(1, topFs * 0.12);
    ctx.strokeStyle = halo;
    ctx.strokeText(top, px, topY);
    ctx.fillStyle = ink;
    ctx.fillText(top, px, topY);

    var botFs = tileFontFit(ctx, bot, side * 0.94, side * 0.286, Math.max(5, side * 0.13));
    ctx.font = '700 ' + botFs + 'px "Segoe UI",system-ui,sans-serif';
    ctx.lineWidth = Math.max(1, botFs * 0.12);
    ctx.strokeStyle = halo;
    ctx.strokeText(bot, px, botY);
    ctx.fillStyle = ink;
    ctx.fillText(bot, px, botY);
  });
  ctx.restore();
}

var LIVE_AN = {
  on: false, gen: 0, handle: null, items: [], picked: [], depth: 0,
  timer: 0, key: '', cid: '', t0: 0, frozen: false, lastUi: 0,
};

// ---- live analysis: continuous deepening on the main lane, lowest priority ----
function liveAnaWanted() {
  if (linkSessionOn()) return false;
  if (S.mode === 'pve' && isAiColor(curColor())) return false;
  return LIVE_AN.on && !RV_MODE && !G.review && !G.over && aiDecorOn() && !aiVsAi();
}

function liveAnaSide() {
  if (S.aiB !== S.aiW) return S.aiB ? 2 : 1;
  return sideByCount();
}
function liveAnaKeyNow() { return G.moves.length + ':' + liveAnaSide() + ':' + boardFp(); }
function liveAnaCidNow() { return 'calc-live-' + G.moves.length; }

function liveAnaStopJob() {
  if (LIVE_AN.handle) { try { LIVE_AN.handle.stop(); } catch (e) {} LIVE_AN.handle = null; }
  if (LIVE_AN.timer) { clearTimeout(LIVE_AN.timer); LIVE_AN.timer = 0; }
  G.ana.busy = false;
}
function liveAnaWipeMarks() {
  G.ana.gen++;
  G.ana.kind = ''; G.ana.busy = false;
  G.ana.marks = []; G.ana.rows = [];
  renderAna(T('anIdle'), true);
  paint();
}
function liveAnaClear() {
  LIVE_AN.gen++;
  liveAnaStopJob();
  LIVE_AN.items = []; LIVE_AN.picked = [];
  LIVE_AN.key = ''; LIVE_AN.cid = ''; LIVE_AN.t0 = 0; LIVE_AN.depth = 0; LIVE_AN.frozen = false; LIVE_AN.lastUi = 0;
  liveDashClockStop();
  liveDashReset();
  paint();
}
function liveAnaUI() {
  if (aiVsAi() && LIVE_AN.on) { LIVE_AN.on = false; liveAnaClear(); }
  if (els.btn_live) {
    els.btn_live.disabled = aiVsAi();
    els.btn_live.title = aiVsAi() ? T('liveAnaBan') : '';
    els.btn_live.classList.toggle('on', LIVE_AN.on);
    els.btn_live.textContent = LIVE_AN.on ? T('liveAnaStop') : T('liveAna');
  }
  anaCalcUI();
}
/* User: when switching calculation modes, stop the previous feature and erase its marks - do not stack two analyses on one board. keep: 'live' | 'scan' | 'bal' | 'fwd'; empty means stop all. */
function anaSolo(keep) {
  if (keep !== 'live' && LIVE_AN.on) {
    LIVE_AN.on = false;
    liveAnaClear();
    liveAnaUI();
  }
  if (keep !== 'scan' && G.ana.kind === 'defend') {
    try { defLiveStop(); } catch (eAS1) {}
    G.ana.autoDefend = false;
    G.ana.defCells = null;
  }
  if (keep !== 'bal' && typeof BAL !== 'undefined' && BAL && BAL.on) {
    try { balAbort(); } catch (eAS2) {}
  }
  if (keep !== 'fwd' && G.fwd && G.fwd.on) {
    try { fwdOff(); } catch (eAS3) {}
  }
  G.ana.gen++;
  G.ana.busy = false;
  if (G.ana.kind !== 'defend' || keep !== 'scan') G.ana.kind = '';
  G.ana.marks = []; G.ana.rows = [];
  if (keep !== 'scan') G.ana.defCells = null;
  PV_HOVER = null; PV_PREVIEW = null; PV_RENDER = null;
  rtClear();
  anaMark(null);
  renderAna(T('anIdle'), true);
  paint();
}

function liveAnaToggle() {
  if (aiVsAi()) { liveAnaUI(); return; }
  if (linkSessionOn()) {
    setStat(null, '连线会话中不使用「分析计算」—— 评估只针对 AI 执色方进行');
    return;
  }
  LIVE_AN.on = !LIVE_AN.on;
  liveAnaUI();
  if (LIVE_AN.on) {
    anaSolo('live');        /* First stop scan / balance and erase their marks */
    LIVE_AN.on = true;      /* anaSolo does not touch live, but confirm once more for safety */
    liveAnaUI();
    aiStandDown();
    bgThinkStop();
    anaLiveStop();
    liveAnaWipeMarks();
    liveDashReset();
    LIVE_AN.frozen = false;
    LIVE_AN.t0 = 0; LIVE_AN.depth = 0;
    liveAnaStart();
    liveDashClockStart();
  } else {
    liveAnaFreeze();
  }
}

/* Analysis points N = N distinct marks on the board + N routes on the right (1:1). Same convention as applyCandidates in the web app.js: gather by engine rank, dedupe by (x,y), skip placeholder stones; when this frame cannot fill N (very early frame / narrow candidate range), fill with points still on the board from the previous frame, never letting the same intersection appear twice or ranks have gaps. */
function liveAnaPick(cs, n, prev) {
  var cap = Math.max(1, Math.min(8, Math.round(n || anaIp())));
  var seen = {}, out = [];
  function add(c) {
    if (!c || out.length >= cap) return;
    var k = c.x + ',' + c.y;
    if (seen[k]) return;
    if (G.board[c.y] && G.board[c.y][c.x]) return;
    seen[k] = 1;
    out.push(c);
  }
  (cs || []).forEach(add);
  (prev || []).forEach(add);
  return out;
}
function liveAnaStrength(c) {
  /* Ranks must match the **displayed score** at the row head (user requirement #1 >= #2 ...): key on the engine EVAL value (mate converted to 9900 + moves); fall back to win rate only when EVAL is missing. Do not sort by win rate instead - win rate is rounded to ten-thousandths and can occasionally invert by 1-4 points against the processed score. */
  var v = evalNum(c && c.raw);
  if (!isNaN(v)) return v;
  if (c && typeof c.wr === 'number') return c.wr * 1000;
  return -1e9;
}
function liveAnaApply(res) {
  /* After stopping / switching to scan, in-flight ticks from the previous round must not come back and write marks and routes. Otherwise analysis circles and a '#1 +M55' set suddenly appear next to scan squares, stacking two analyses on one board. */
  if (!LIVE_AN.on || G.ana.kind === 'defend') return;
  var cs = ((res && res.candidates) || []).filter(function (c) {
    return c && c.x >= 0 && c.y >= 0 && !(G.board[c.y] && G.board[c.y][c.x]);
  }).map(function (c, i) {
    return { x: c.x, y: c.y, ev: fmtEval(c.eval), raw: c.eval,
             wr: (typeof c.winrate === 'number') ? c.winrate : 0.5,
             wrKnown: !!c.wrKnown,
             depth: c.depth || 0, rank: i, line: c.line || [] };
  });
  /* Ranks and scores must be monotonic (#1 >= #2 ...): the host has already sorted by sortRootMoves, this is a second safety net so candidate tables from any source never put a lower score first. */
  cs.sort(function (a, b) { return liveAnaStrength(b) - liveAnaStrength(a); });
  LIVE_AN.items = cs;
  LIVE_AN.picked = liveAnaPick(cs, anaIp(), LIVE_AN.picked);
  setPvLine((LIVE_AN.picked[0] && LIVE_AN.picked[0].line) || [], liveAnaSide());
  /* Marks and routes use the same table - the old implementation used picked (trimmed by the win-rate-difference rule) for marks and items for routes, so with 'N points' the board had only 2 circles while the right side showed 3 routes. */
  rtSet(LIVE_AN.picked, liveAnaSide());
  // On the engine's final frame also write eval / best point back to the dashboard (the old code never wrote these two cells,
  // so after analysis started, Eval stayed stuck on the previous AI move's score).
  if (cs[0] && els.st_best) els.st_best.textContent = coordName(cs[0].x, cs[0].y);
  if (cs[0]) dashEvalSet(cs[0].raw, liveAnaSide());
  if (LIVE_AN.picked.some(function (c) { return /^[+-]?M\d+$/i.test(String(c.ev)); }))
    LIVE_AN.mate = true;
  var d = (res && res.depth) || 0;
  if (d > LIVE_AN.depth) LIVE_AN.depth = d;
  G.ana.marks = LIVE_AN.picked.map(function (c, i) {
    return { live: true, x: c.x, y: c.y, wr: c.wr, ev: c.ev, rank: i, depth: LIVE_AN.depth };
  });
  var now = Date.now();
  if (now - LIVE_AN.lastUi >= 620) {
    LIVE_AN.lastUi = now;
    liveAnaRows();
    renderAna(T('liveAnaRun').replace('{d}', String(LIVE_AN.depth || 0)), true);
  }
  if (now - (LIVE_AN.lastPaint || 0) >= 260) { LIVE_AN.lastPaint = now; paint(); }
}
function liveAnaRows() {
  G.ana.rows = (LIVE_AN.picked || []).map(function (c, i) {
    return { i: i, badge: String(i + 1), coord: coordName(c.x, c.y),
             eval: Math.round((c.wr || 0) * 100) + '%  ' + c.ev, pv: '' };
  });
  renderAna(T('liveAnaRun').replace('{d}', String(LIVE_AN.depth || 0)), true);
}

/* ==== Routes: lay one PV line per candidate (modelled on gomocalc's bestline table) ==== Each row = rank / depth / win rate+score / the whole PV coordinate chain. Hovering a coordinate previews that line up to that move (translucent stones on the board); clicking once pins the preview (click again to cancel) so a search refresh does not wipe it. */
var RT_DATA = { rows: [], pin: null, key: "" };
function rtKeyOf(rows) {
  return rows.map(function (r) {
    /* structure only (point + whole line): depth / score changes go through
       rtPatchText so the DOM is never rebuilt mid-hover */
    return r.coord[0] + "," + r.coord[1] + "/" +
      r.line.map(function (q) { return q[0] + "," + q[1]; }).join(" ");
  }).join("|");
}
function rtClear() {
  RT_DATA.rows = []; RT_DATA.pin = null; RT_DATA.key = ""; RT_DATA.mode = "";
  if (typeof PV_PREVIEW !== "undefined" && PV_PREVIEW) PV_PREVIEW = null;
  rtRender();
}
function rtSet(cands, side) {
  var cap = Math.max(1, Math.min(8, anaIp()));
  var rows = (cands || []).slice(0, cap).map(function (c) {
    var line = (c.line && c.line.length) ? c.line : [[c.x, c.y]];
    return {
      coord: [c.x, c.y], depth: c.depth || 0,
      wr: (typeof c.winrate === "number") ? c.winrate : (typeof c.wr === "number" ? c.wr : null),
      ev: (c.eval != null) ? c.eval : (c.ev || ""),
      line: line.map(function (q) { return [q[0] | 0, q[1] | 0]; }),
      side: side || curColor(),
    };
  });
  /* When only a number (depth/score) changes, do not rebuild the DOM - otherwise live analysis re-lays out every 300 ms, wiping the preview at the moment of hover and jumping the scrollbar back to the top. */
  var key = rtKeyOf(rows);
  var same = (key === RT_DATA.key) && els.rtList && els.rtList.querySelector('.rt-row');
  RT_DATA.rows = rows; RT_DATA.key = key; RT_DATA.mode = 'live';
  if (RT_DATA.pin && RT_DATA.pin.r >= rows.length) RT_DATA.pin = null;
  if (same) { rtPatchText(); rtSelPaint(); }
  else rtRender();
}
/* Uniform route-row convention (zh/en from the same source, never mix 'depth / eval / score' in copy): #1 +389 d25 win 53.9% H8 I9 G7 ... - Score = engine eval (rt-s) - Depth = completed full round (rt-d, d prefix) - Win rate = viewpoint of that row's first move (rt-w, with a 'Win / win' label) */
function rtWinTxt(r) {
  if (r.wr == null || isNaN(+r.wr)) return '';
  var pct = Math.round((+r.wr) * 1000) / 10;
  return T('rtWin') + ' ' + pct.toFixed(1) + '%';
}
function escA(s) {
  return escHtml(s == null ? '' : s).replace(/"/g, '&quot;');
}
/* Scores always carry a sign: prefix + for positive (raw numbers from scan analysis like 573 -> +573), keep +M53 / -M53 for mates */
function rtEvTxt(ev) {
  var s = (ev == null) ? '' : String(ev).trim();
  if (!s) return '–';
  if (/^[+\-]/.test(s) || /^M/i.test(s) || /^dM/i.test(s)) return s;
  if (/^\d/.test(s)) return '+' + s;
  return s;
}
function rtHdrHtml(ri, r) {
  var ev = String(r.ev == null ? '' : r.ev);
  var wt = rtWinTxt(r);
  return '<div class="rt-h">' +
    '<b class="rt-i">#' + (ri + 1) + '</b>' +
    '<span class="rt-s' + (/^-/.test(ev) ? ' neg' : '') + '" title="' + escA(T('rtScoreTip')) + '">' +
      escHtml(ev) + '</span>' +
    '<span class="rt-d" title="' + escA(T('rtDepthTip')) + '">d' + (r.depth || 0) + '</span>' +
    (wt ? '<span class="rt-w" title="' + escA(T('rtWinTip')) + '">' + escHtml(wt) + '</span>' : '') +
    '</div>';
}
function rtPatchText() {
  var box = els.rtList;
  if (!box) return;
  var rowsEls = box.querySelectorAll('.rt-row');
  for (var i = 0; i < rowsEls.length && i < RT_DATA.rows.length; i++) {
    var r = RT_DATA.rows[i], el = rowsEls[i];
    var d = el.querySelector('.rt-d'), w = el.querySelector('.rt-w'), e = el.querySelector('.rt-s');
    if (d) d.textContent = 'd' + (r.depth || 0);
    if (w) w.textContent = rtWinTxt(r);
    if (e) {
      var ev = String(r.ev == null ? '' : r.ev);
      e.textContent = ev;
      e.classList.toggle('neg', /^-/.test(ev));
    }
  }
}
/* Empty state: placeholder hint + convention note (score/depth/win rate) all centred inside the routes box; once any route appears (Analyze / scan / balance) the whole block is removed, routes start at the top, and no explanatory text remains outside the box. */
function rtEmptyHtml() {
  return '<div class="rt-empty"><div class="rt-empty-msg">' + escHtml(T('rtEmpty')) +
    '</div><div class="rt-empty-lg">' + escHtml(T('rtLegend')) + '</div></div>';
}
/* Scan route list: one row per engine candidate, no cap (the engine's caution range
   already bounds the set). Frames reorder candidates, but rows are reused by coordinate
   and updated in place, so there is no full rebuild and no scroll jump. */
function rtScanLineKey(r) {
  return r.line.map(function (q) { return q[0] + ',' + q[1]; }).join(' ');
}
function rtMakeScanRow(r, ri) {
  var el = document.createElement('div');
  el.className = 'rt-row';
  el.setAttribute('data-k', r.coord[0] + ',' + r.coord[1]);
  el.innerHTML = '<div class="rt-h">' +
    '<b class="rt-i"></b><span class="rt-s" title="' + escA(T('rtScoreTip')) + '"></span>' +
    '<span class="rt-d" title="' + escA(T('rtDepthTip')) + '"></span>' +
    '<span class="rt-w" title="' + escA(T('rtWinTip')) + '"></span>' +
    '</div><div class="rt-line pv-box"></div>';
  rtFillScanRow(el, r, ri, true);
  return el;
}
function rtFillScanRow(el, r, ri, forceLine) {
  el.setAttribute('data-r', String(ri));
  var iEl = el.querySelector('.rt-i');
  if (iEl) iEl.textContent = '#' + (ri + 1);
  var sEl = el.querySelector('.rt-s');
  if (sEl) {
    var ev = String(r.ev == null ? '–' : r.ev);
    sEl.textContent = ev;
    sEl.classList.toggle('neg', /^-/.test(ev));
  }
  var dEl = el.querySelector('.rt-d');
  if (dEl) dEl.textContent = 'd' + (r.depth || 0);
  var wEl = el.querySelector('.rt-w');
  if (wEl) wEl.textContent = rtWinTxt(r);
  var lineEl = el.querySelector('.rt-line');
  if (lineEl) {
    var lk = rtScanLineKey(r);
    if (forceLine || lineEl.getAttribute('data-lk') !== lk) {
      lineEl.setAttribute('data-lk', lk);
      lineEl.innerHTML = r.line.map(function (q, i) {
        return '<b class="pv-mv rt-mv' + (i === 0 ? ' best' : '') + '" data-r="' + ri +
               '" data-i="' + i + '">' + escHtml(coordName(q[0], q[1])) + '</b>';
      }).join('');
    } else {
      [].forEach.call(lineEl.querySelectorAll('.rt-mv'), function (ch) {
        ch.setAttribute('data-r', String(ri));
      });
    }
  }
}
function rtSetScan(cells, side) {
  var pinKey = null, pinI = 0;
  if (RT_DATA.pin && RT_DATA.rows[RT_DATA.pin.r]) {
    var pr = RT_DATA.rows[RT_DATA.pin.r];
    pinKey = pr.coord[0] + ',' + pr.coord[1];
    pinI = RT_DATA.pin.i || 0;
  }
  var rows = (cells || []).map(function (c) {
    var line = (c.line && c.line.length) ? c.line : [[c.x, c.y]];
    return {
      coord: [c.x, c.y], depth: c.depth || 0,
      wr: (typeof c.wr === 'number') ? c.wr : ((typeof c.pct === 'number') ? c.pct / 100 : 0.5),
      ev: rtEvTxt((c.evalTxt && c.evalTxt !== '') ? c.evalTxt : null),
      line: line.map(function (q) { return [q[0] | 0, q[1] | 0]; }),
      side: side || curColor(),
    };
  });
  RT_DATA.rows = rows; RT_DATA.key = 'scan'; RT_DATA.mode = 'scan';
  RT_DATA.pin = null;
  if (pinKey) {
    for (var ri = 0; ri < rows.length; ri++) {
      if (rows[ri].coord[0] + ',' + rows[ri].coord[1] === pinKey) {
        RT_DATA.pin = { r: ri, i: Math.min(pinI, Math.max(0, rows[ri].line.length - 1)) };
        break;
      }
    }
  }
  var box = els.rtList;
  if (!box) return;
  if (!rows.length) {
    box.innerHTML = rtEmptyHtml();
    return;
  }
  rtBind(box);
  var oldTop = box.scrollTop;
  var ph = box.querySelector('.rt-empty');
  if (ph) box.removeChild(ph);
  var existing = {};
  [].forEach.call(box.querySelectorAll('.rt-row'), function (el) {
    var k = el.getAttribute('data-k');
    if (k) existing[k] = el;
  });
  var live = {};
  rows.forEach(function (r, ri) {
    var k = r.coord[0] + ',' + r.coord[1];
    var el = existing[k] || rtMakeScanRow(r, ri);
    rtFillScanRow(el, r, ri, !existing[k]);
    box.appendChild(el);          /* Reorder by engine rank (reusing nodes) */
    live[k] = 1;
  });
  [].forEach.call(box.querySelectorAll('.rt-row'), function (el) {
    var k = el.getAttribute('data-k');
    if (k && !live[k]) box.removeChild(el);
  });
  box.scrollTop = oldTop;
  if (RT_DATA.pin) rtApplyPin();
  rtSelPaint();
}

/* 2026-11-05 (user): balance points also lay related routes - two-point balance -> 2 routes, one point -> 1, row format identical to other routes (#1 score d win rate coordinate chain), mapped 1:1 to the balance marks on the board. Kept after stopping the balance search; wiped with rtClear on switching analysis / placing a stone / Clear Calculations. */
function rtSetBal(rows) {
  rows = rows || [];
  if (!rows.length) { if (RT_DATA.mode === 'bal') rtClear(); return; }
  var key = 'bal|' + rows.map(function (r) {
    return r.coord[0] + ',' + r.coord[1] + '/' +
      r.line.map(function (q) { return q[0] + ',' + q[1]; }).join(' ');
  }).join('|');
  var same = (key === RT_DATA.key) && els.rtList && els.rtList.querySelector('.rt-row');
  RT_DATA.rows = rows; RT_DATA.key = key; RT_DATA.mode = 'bal';
  if (RT_DATA.pin && RT_DATA.pin.r >= rows.length) RT_DATA.pin = null;
  if (same) { rtPatchText(); rtSelPaint(); } else rtRender();
}
function rtRender() {
  var box = els.rtList;
  if (!box) return;
  if (!RT_DATA.rows.length) {
    box.innerHTML = rtEmptyHtml();
    return;
  }
  var html = "";
  RT_DATA.rows.forEach(function (r, ri) {
    /* Each row = a 'header' (rank / score / depth / win rate) + a route code box in the same style as the engine log. Uniform format: #1 +389 d25 win 53.9% H8 I9 G7 ... The rank always equals the array index; when an old point exits, the whole row is rebuilt as rtKeyOf changes, so no duplicate or empty rows. */
    html += '<div class="rt-row" data-r="' + ri + '">' +
      rtHdrHtml(ri, r) +
      '<div class="rt-line pv-box">' + r.line.map(function (q, i) {
        return '<b class="pv-mv rt-mv' + (i === 0 ? " best" : "") + '" data-r="' + ri +
               '" data-i="' + i + '">' + escHtml(coordName(q[0], q[1])) + "</b>";
      }).join("") + "</div></div>";
  });
  box.innerHTML = html;
  rtBind(box);
  rtSelPaint();
}
function rtSelPaint() {
  var box = els.rtList;
  if (!box) return;
  var pin = RT_DATA.pin;
  var kids = box.querySelectorAll(".rt-mv");
  for (var i = 0; i < kids.length; i++) {
    var on = !!pin && +kids[i].getAttribute("data-r") === pin.r && +kids[i].getAttribute("data-i") === pin.i;
    kids[i].classList.toggle("sel", on);
  }
}
function rtHover(ri, i) {
  var r = RT_DATA.rows[ri];
  if (!r || i < 0 || i >= r.line.length) return;
  PV_RENDER = r.line.map(function (q) { return [q[0], q[1]]; });
  PV_SIDE = r.side;
  PV_HOVER = { i: i, x: r.line[i][0], y: r.line[i][1], seq: i + 1 };
  PV_PREVIEW = null;
  paint();
}
function rtApplyPin() {
  var pin = RT_DATA.pin;
  if (!pin) return;
  var r = RT_DATA.rows[pin.r];
  if (!r) { RT_DATA.pin = null; return; }
  PV_HOVER = null;
  PV_PREVIEW = {
    moves: r.line.slice(0, pin.i + 1).map(function (q) { return [q[0], q[1]]; }),
    side: r.side,
  };
}
/* Double-clicking any move in a route = play that line up to that move (gomocalc's double-click behaviour): first stop the running analysis / scan, then place each move for real; review / routes refresh along with it. */
function rtCommit(ri, i) {
  var r = RT_DATA.rows[ri];
  if (!r || !r.line || i < 0 || i >= r.line.length) return;
  if (G.ana.busy) {
    try { if (G.ana.kind === 'defend') anaDefendStop(); else if (LIVE_AN.on) liveAnaToggle(); } catch (eRC) {}
  }
  RT_DATA.pin = null; PV_HOVER = null; PV_PREVIEW = null;
  var n = 0;
  for (var k = 0; k <= i; k++) {
    var q = r.line[k];
    if (!q || !place(q[0], q[1])) break;
    n++;
  }
  if (!n) { paint(); return; }
  afterMove();
  paint();
}

function rtBind(box) {
  if (box.__rtBound) return;
  box.__rtBound = 1;
  box.addEventListener("mouseover", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    rtHover(+t.getAttribute("data-r"), +t.getAttribute("data-i"));
  });
  box.addEventListener("mouseout", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    if (RT_DATA.pin) { rtApplyPin(); paint(); return; }
    if (!PV_HOVER && !PV_PREVIEW) return;
    PV_HOVER = null; PV_PREVIEW = null;
    paint();
  });
  box.addEventListener("click", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    var ri = +t.getAttribute("data-r"), i = +t.getAttribute("data-i");
    var same = RT_DATA.pin && RT_DATA.pin.r === ri && RT_DATA.pin.i === i;
    RT_DATA.pin = same ? null : { r: ri, i: i };
    if (RT_DATA.pin) rtApplyPin();
    else { PV_HOVER = null; PV_PREVIEW = null; }
    rtSelPaint();
    paint();
  });
  /* Double-click: play this route up to move i (gomocalc's 'double-click a route to set the position') */
  box.addEventListener("dblclick", function (e) {
    var t = e.target && e.target.closest ? e.target.closest(".rt-mv") : null;
    if (!t) return;
    e.preventDefault();
    rtCommit(+t.getAttribute("data-r"), +t.getAttribute("data-i"));
  });
}
/* ==== Route box scroll isolation ==== While the pointer is inside the Routes box, the wheel scrolls only inside it; even at the top/bottom boundary the outer card does not move. Only after accumulating 5 more wheel notches in the same direction (trackpads map to equivalent scroll amount) is that hand's scrolling handed to the outer scrollable container and the counter cleared; reverse direction likewise. When the box content is too short to scroll, the outer container is not intercepted. Gesture timeout 320 ms: inertial trackpad scrolling delivers wheel events continuously, so after handoff the outer scroll continues smoothly. */
function rtWheelUnits(e) {
  var dy = e.deltaY || 0;
  if (e.deltaMode === 1) return dy / 3;      /* Row: one notch ~= 3 rows */
  if (e.deltaMode === 2) return dy;          /* Page: one page ~= one notch */
  return dy / 100;                           /* Chromium mouse one click = 100 px */
}
function rtWheelDeltaPx(e, units) {
  if (e.deltaMode === 0) return e.deltaY || 0;
  return units * 100;
}
function rtOuterScroller(el) {
  var p = el && el.parentElement;
  while (p && p !== document.body && p !== document.documentElement) {
    var cs = getComputedStyle(p);
    var oy = cs.overflowY;
    if ((oy === 'auto' || oy === 'scroll') && p.scrollHeight > p.clientHeight + 1) return p;
    p = p.parentElement;
  }
  return null;
}
function rtWheelIsolate() {
  var box = els.routesBox;
  if (!box || box.__rtWheel) return;
  box.__rtWheel = 1;
  var ctx = { dir: 0, acc: 0, hand: false, t: 0 };
  box.addEventListener('wheel', function (e) {
    var list = els.rtList;
    if (!list) return;
    var units = rtWheelUnits(e);
    if (!units) return;
    var dir = units > 0 ? 1 : -1;
    var maxTop = list.scrollHeight - list.clientHeight;
    /* Content too short to scroll: do not intercept at all, pass to outer (matching 'do not intercept outer') */
    if (maxTop <= 1) { ctx.dir = 0; ctx.acc = 0; ctx.hand = false; return; }
    var now = Date.now();
    var atBottom = list.scrollTop >= maxTop - 1;
    var atTop = list.scrollTop <= 1;
    var boundary = (dir > 0 && atBottom) || (dir < 0 && atTop);
    var px = rtWheelDeltaPx(e, units);
    if (!boundary) {
      /* Box scrollable: intercept the native scroll chain, move only inside, so one event does not pass leftover delta to the outer */
      e.preventDefault();
      list.scrollTop += px;
      ctx.dir = 0; ctx.acc = 0; ctx.hand = false; ctx.t = now;
      return;
    }
    /* At boundary: if direction changed, restart; inertial continuation within the same gesture (<320 ms) passes straight through */
    if (dir !== ctx.dir) { ctx.dir = dir; ctx.acc = 0; ctx.hand = false; }
    if (ctx.hand && now - ctx.t < 320) {
      e.preventDefault();
      var outer = rtOuterScroller(box);
      if (outer) outer.scrollTop += px;
      ctx.t = now;
      return;
    }
    if (ctx.hand && now - ctx.t >= 320) { ctx.hand = false; ctx.acc = 0; }
    ctx.t = now;
    var add = Math.abs(units);
    if (ctx.acc + add < 5) {
      /* Fewer than 5 notches: only record, outer never moves */
      ctx.acc += add;
      e.preventDefault();
      return;
    }
    /* 5 notches accumulated: hand off to outer, reset the counter */
    ctx.acc = 0;
    ctx.hand = true;
    e.preventDefault();
    var outer2 = rtOuterScroller(box);
    if (outer2) outer2.scrollTop += px;
  }, { passive: false });
}
function liveAnaStart() {
  if (!LIVE_AN.on) return;
  // While the AI thinks (G.busy) the engine is exclusively owned by that ask, analysis starts later;
  // otherwise they compete and the AI's search is repeatedly interrupted, getting shallower each time.
  if (G.busy) { liveAnaScheduleRetry(220); return; }
  if (!liveAnaWanted()) return;
  var gen = ++LIVE_AN.gen;
  liveAnaStopJob();
  var mvN = G.moves.length;
  var side = liveAnaSide();
  var cid = liveAnaCidNow();
  LIVE_AN.cid = cid;
  LIVE_AN.key = liveAnaKeyNow();
  LIVE_AN.mate = false;
  if (!LIVE_AN.t0) LIVE_AN.t0 = Date.now();
  G.ana.busy = true; G.ana.kind = 'live';
  renderAna(T('liveAnaRun').replace('{d}', String(LIVE_AN.depth || 0)), true);
  var ended = false;
  var h = LocalAI.live({
    board: G.board, moveList: [], matchMs: 600000, turnMs: 3600000, timeUsedMs: 0,
    topN: anaIp(), rule: engineRule(), cid: cid, lane: 'main', side: side,
    liveId: LocalAI.nextLiveId(), tag: T('tagLiveAna'),
  }, function (res) {
    if (gen !== LIVE_AN.gen) return;
    if (G.moves.length !== mvN || LIVE_AN.key !== liveAnaKeyNow()) { liveAnaBoardChanged(); return; }
    liveAnaApply(res);
  }, function (res) {
    ended = true;
    if (gen !== LIVE_AN.gen) return;
    // 'After evaluation, placing a stone made evaluation fail again' (user report): the host now runs live in
    // unlimited-time analysis mode, normally ending only on stop / a move preemption; but if the engine still finishes on its own
    // (old weights / abnormal ack), also draw this frame's terminal result so the dashboard is not left blank.
    try {
      if (res && res.candidates && res.candidates.length &&
          G.moves.length === mvN && LIVE_AN.key === liveAnaKeyNow()) liveAnaApply(res);
    } catch (eLE0) {}
    G.ana.busy = false;
    LIVE_AN.handle = null;
    if (LIVE_AN.on && !LIVE_AN.mate && liveAnaWanted()) liveAnaScheduleRetry(350);
  });
  if (!ended && gen === LIVE_AN.gen) LIVE_AN.handle = h;
  if (LIVE_AN.on) liveDashClockStart();
}
function liveAnaScheduleRetry(ms) {
  if (!LIVE_AN.on || !liveAnaWanted()) return;
  if (LIVE_AN.timer) clearTimeout(LIVE_AN.timer);
  LIVE_AN.timer = setTimeout(function () { LIVE_AN.timer = 0; liveAnaStart(); }, ms || 350);
}

function liveAnaFreeze() {
  LIVE_AN.on = false;
  LIVE_AN.gen++;
  liveAnaStopJob();
  LIVE_AN.frozen = true;
  liveDashClockStop();
  liveAnaUI();
  G.ana.busy = false; G.ana.kind = '';
  G.ana.marks = (LIVE_AN.picked || []).map(function (c, i) {
    return { live: true, x: c.x, y: c.y, wr: c.wr, ev: c.ev, rank: i, depth: LIVE_AN.depth };
  });
  G.ana.rows = (LIVE_AN.picked || []).map(function (c, i) {
    return { i: i, badge: String(i + 1), coord: coordName(c.x, c.y),
             eval: Math.round((c.wr || 0) * 100) + '%  ' + c.ev, pv: '' };
  });
  renderAna(T('liveAnaStopped').replace('{d}', String(LIVE_AN.depth || 0)));
  paint();
  bgThinkSchedule(300);
}

function liveAnaTouch(restartMs) {
  if (!LIVE_AN.on && !LIVE_AN.frozen) return false;
  LIVE_AN.gen++;
  liveAnaStopJob();
  LIVE_AN.items = []; LIVE_AN.picked = []; LIVE_AN.depth = 0;
  LIVE_AN.lastUi = 0; LIVE_AN.frozen = false; LIVE_AN.mate = false;
  PV_HOVER = null; PV_PREVIEW = null; setPvLine([]);
  liveAnaWipeMarks();
  if (LIVE_AN.on) {
    LIVE_AN.timer = setTimeout(function () { LIVE_AN.timer = 0; liveAnaStart(); },
                               restartMs == null ? 160 : restartMs);
  }
  return true;
}

function liveAnaBoardChanged() {
  // Position changed = all previous round's live stats / eval score are invalid. The old code only restarted the job without deleting the lane,
  // so until the new job's first tick (a deep iteration may be silent for tens of seconds) the UI stayed on the previous move's numbers.
  if (LIVE_AN.on || LIVE_AN.frozen) {
    LIVE_AN.t0 = 0; LIVE_AN.key = '';
    LIVE_AN.cid = liveAnaCidNow();
    liveDashReset();
  }
  liveAnaTouch(120);
}

var BG_AN = { gen: 0, handle: null, key: '', timer: 0 };

function bgThinkBusyBy() {
  if (aiVsAi()) return 'ai';
  if (LIVE_AN.on) return 'an';
  if (G.ana && G.ana.busy) return 'an';
  if (G.fwd && G.fwd.busy) return 'fwd';
  return '';
}
function bgThinkYield() {
  if (bgThinkBusyBy() || !bgThinkWanted()) {
    if (BG_AN.handle || BG_AN.timer) bgThinkStop();
  }
  bgThinkHintSync();
}
function bgThinkHintSync() {
  var h = els.t_bgThinkHint;
  if (!h) return;
  // Screenshot: the hint became 'A calculation is running, auto-paused · A calculation is running, auto-paused':
  // the old logic treated the DOM's current text as the base - if hint had already been rewritten to the tag on first sync,
  // a later applyLang() removed data-base, and the next beat treated the tag as the base,
  // so the tag was concatenated twice. The base must always come from the i18n original, never be inferred from the DOM.
  var base = T('bgThinkHint') || '';
  if (h.getAttribute('data-base') !== base) h.setAttribute('data-base', base);
  var why = bgThinkBusyBy();
  var tag = '';
  if (why === 'ai') tag = T('bgThinkOffAi');
  else if (why) tag = T('bgThinkOffBusy');
  var want = tag ? (base ? (base + ' · ' + tag) : tag) : base;
  if (h.textContent !== want) h.textContent = want;
  h.classList.toggle('bg-off', !!tag);
}

function bgThinkIntroOnce() {
  try {
    if (sessionStorage.getItem('gb.bgThinkIntro')) return;
    sessionStorage.setItem('gb.bgThinkIntro', '1');
  } catch (e) { return; }
}

function bgThinkWanted() {
  if (!S.bgThink || G.engineOffline || bgThinkBusyBy()) return false;
  if (!S.aiB && !S.aiW) return false;
  if (S.mode !== 'pve' || S.paused) return false;
  if (linkSessionOn() || LINK_MODE || VIS_MODE || RV_MODE || G.review || G.over || G.busy) return false;
  if (openActive()) return false;
  if (isAiColor(curColor())) return false;
  return true;
}
function bgThinkKeyNow() { return G.moves.length + ':' + curColor() + ':' + boardFp(); }
function bgThinkStop() {
  BG_AN.gen++;
  BG_AN.key = '';
  if (BG_AN.timer) { clearTimeout(BG_AN.timer); BG_AN.timer = 0; }
  if (BG_AN.handle) { try { BG_AN.handle.stop(); } catch (e) {} BG_AN.handle = null; }
}
// ---- background thinking: engine-native pondering between our moves ----
function bgThinkSchedule(ms) {
  if (BG_AN.timer || !bgThinkWanted()) return;
  BG_AN.timer = setTimeout(function () { BG_AN.timer = 0; bgThinkStart(); }, ms == null ? 400 : ms);
}
function bgThinkKick(ms) {
  if (!bgThinkWanted()) {
    if (BG_AN.handle || BG_AN.timer) bgThinkStop();
    return;
  }
  var key = bgThinkKeyNow();
  if ((BG_AN.handle && BG_AN.key === key) || (BG_AN.timer && BG_AN.key === key)) return;
  bgThinkStop();
  BG_AN.key = key;
  bgThinkSchedule(ms == null ? 200 : ms);
}
function bgThinkStart() {  }

function bgThinkHaltEngine() {
  if (G.busy) return;
  if (G.ana && G.ana.busy) return;
  if (G.fwd && G.fwd.busy) return;
  try { LocalAI.stopLane('main'); } catch (e) {}
}

function boardDecided() {
  var b = G.board, N2 = b.length;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var y = 0; y < N2; y++) for (var x = 0; x < N2; x++) {
    var c = b[y][x];
    if (!c) continue;
    for (var d = 0; d < 4; d++) {
      var dx = DIR[d][0], dy = DIR[d][1];
      if (y - dy >= 0 && y - dy < N2 && x - dx >= 0 && x - dx < N2 && b[y - dy][x - dx] === c) continue;
      var n = 0, px = x, py = y;
      while (px >= 0 && py >= 0 && px < N2 && py < N2 && b[py][px] === c) { n++; px += dx; py += dy; }
      if (n >= 5) return true;
      if (n === 4) {
        var ex = x - dx, ey = y - dy;
        if (ex >= 0 && ey >= 0 && ex < N2 && ey < N2 && !b[ey][ex] &&
            px >= 0 && py >= 0 && px < N2 && py < N2 && !b[py][px]) return true;
      }
    }
  }
  return false;
}

function sideByCount() {
  var bn = 0, wn = 0;
  for (var y = 0; y < G.board.length; y++) for (var x = 0; x < G.board.length; x++) {
    if (G.board[y][x] === 1) bn++; else if (G.board[y][x] === 2) wn++;
  }
  return bn > wn ? 2 : 1;
}

function streamWindowMs() { return Math.round(Math.max(4000, (S.turnMs || 2000) * 4.5)); }
function streamGapMs() { return 120; }

var VCX_BUDGET = 600000;

var VCX_VCF_DEPTH = 64;
var VCX_VCT_DEPTH = 32;
var VCX_VCT_ATK_MAX = 16;
var VCX_WORKER_TIMEOUT = 8000;
var VCX_WORKER_DEEP = 30000;
var VCX_STEP_TIMEOUT = 2500;

var VCX_FORBID = false;

var VCX_EXACT_1 = false;
var VCX_EXACT_2 = false;
var vcxUsed = 0;

function vcxAnalyze(b, x, y, c) {
  vcxUsed++;
  var threats = [], seen = {}, win = false;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var d = 0; d < 4; d++) {
    var dx = DIR[d][0], dy = DIR[d][1];
    for (var k = -4; k <= 0; k++) {
      var x0 = x + dx * k, y0 = y + dy * k;
      var xe = x0 + dx * 4, ye = y0 + dy * 4;
      if (x0 < 0 || y0 < 0 || xe < 0 || ye < 0 || x0 >= N || y0 >= N || xe >= N || ye >= N) continue;
      var nC = 1, dead = false;
      var qs = [];
      for (var m = 0; m < 5; m++) {
        if (m === -k) continue;
        var cx = x0 + dx * m, cy = y0 + dy * m;
        var v = b[cy][cx];
        if (v === c) nC++;
        else if (v === 0) qs.push(cy * N + cx);
        else { dead = true; break; }
      }
      if (dead) continue;
      if (nC === 5) {

        if (c === 1 ? VCX_EXACT_1 : VCX_EXACT_2) {
          var rl = 1, s1, cxx, cyy;
          for (s1 = 1; s1 <= 5; s1++) { cxx = x + dx * s1; cyy = y + dy * s1; if (cxx < 0 || cyy < 0 || cxx >= N || cyy >= N || b[cyy][cxx] !== c) break; rl++; }
          for (s1 = 1; s1 <= 5; s1++) { cxx = x - dx * s1; cyy = y - dy * s1; if (cxx < 0 || cyy < 0 || cxx >= N || cyy >= N || b[cyy][cxx] !== c) break; rl++; }
          if (rl !== 5) continue;
        }
        win = true; return { win: true, threats: threats };
      }
      if (nC === 4 && qs.length === 1 && !seen[qs[0]]) { seen[qs[0]] = 1; threats.push(qs[0]); }
    }
  }
  return { win: win, threats: threats };
}

function vcxDefCanFive(b, def) {
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x]) continue;
    vcxUsed++;
    for (var d = 0; d < 4; d++) {
      var dx = DIR[d][0], dy = DIR[d][1];
      for (var k = -4; k <= 0; k++) {
        var x0 = x + dx * k, y0 = y + dy * k;
        var xe2 = x0 + dx * 4, ye2 = y0 + dy * 4;
        if (x0 < 0 || y0 < 0 || xe2 < 0 || ye2 < 0 || x0 >= N || y0 >= N || xe2 >= N || ye2 >= N) continue;
        var nC = 1, dead = false;
        for (var m = 0; m < 5; m++) {
          if (m === -k) continue;
          var v = b[y0 + dy * m][x0 + dx * m];
          if (v === def) nC++;
          else if (v !== 0) { dead = true; break; }
        }
        if (!dead && nC === 5) {

          if (def === 1 ? VCX_EXACT_1 : VCX_EXACT_2) {
            var rl2 = 1, s2, cx2b, cy2b;
            for (s2 = 1; s2 <= 5; s2++) { cx2b = x + dx * s2; cy2b = y + dy * s2; if (cx2b < 0 || cy2b < 0 || cx2b >= N || cy2b >= N || b[cy2b][cx2b] !== def) break; rl2++; }
            for (s2 = 1; s2 <= 5; s2++) { cx2b = x - dx * s2; cy2b = y - dy * s2; if (cx2b < 0 || cy2b < 0 || cx2b >= N || cy2b >= N || b[cy2b][cx2b] !== def) break; rl2++; }
            if (rl2 !== 5) continue;
          }
          return true;
        }
      }
    }
  }
  return false;
}

function vcxNearStone(b, x, y) {
  for (var dy = -2; dy <= 2; dy++) for (var dx = -2; dx <= 2; dx++) {
    var nx = x + dx, ny = y + dy;
    if (nx >= 0 && ny >= 0 && nx < N && ny < N && b[ny][nx]) return true;
  }
  return false;
}

function vcxRunLenAt(b, q, c) {
  c = c || 1;
  var x = q % N, y = (q / N) | 0, DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  b[y][x] = c;
  var best = 1;
  for (var d = 0; d < 4; d++) {
    var dx = DIR[d][0], dy = DIR[d][1], run = 1, s;
    for (s = 1; s <= 5; s++) { var cx = x + dx * s, cy = y + dy * s; if (cx < 0 || cy < 0 || cx >= N || cy >= N || b[cy][cx] !== c) break; run++; }
    for (s = 1; s <= 5; s++) { var cx2 = x - dx * s, cy2 = y - dy * s; if (cx2 < 0 || cy2 < 0 || cx2 >= N || cy2 >= N || b[cy2][cx2] !== c) break; run++; }
    if (run > best) best = run;
  }
  b[y][x] = 0;
  return best;
}

function vcxOverlineAt(b, q) { return vcxRunLenAt(b, q, 1) >= 6; }

function vcxFiveReal(b, q, c) {
  var x = q % N, y = (q / N) | 0;
  if (x < 0 || y < 0 || x >= N || y >= N || b[y][x]) return false;
  var need = (c === 1) ? VCX_EXACT_1 : VCX_EXACT_2;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  b[y][x] = c;
  var hit = false;
  for (var d = 0; d < 4 && !hit; d++) {
    var dx = DIR[d][0], dy = DIR[d][1];
    for (var k = -4; k <= 0; k++) {
      var x0 = x + dx * k, y0 = y + dy * k, xe = x0 + dx * 4, ye = y0 + dy * 4;
      if (x0 < 0 || y0 < 0 || xe < 0 || ye < 0 || x0 >= N || y0 >= N || xe >= N || ye >= N) continue;
      var full = true;
      for (var m = 0; m < 5; m++) if (b[y0 + dy * m][x0 + dx * m] !== c) { full = false; break; }
      if (full) { hit = true; break; }
    }
  }
  b[y][x] = 0;
  if (!hit) return false;
  if (!need) return true;
  return vcxRunLenAt(b, q, c) === 5;
}

function vcxRealThreats(b, arr, c, ax, ay) {
  c = c || 1;
  var need = (c === 1) ? VCX_EXACT_1 : VCX_EXACT_2;
  var forbid = VCX_FORBID && c === 1;
  if (!need && !forbid) return arr;
  var anchored = (ax != null && ax >= 0);
  if (anchored) b[ay][ax] = c;
  var out = [];
  for (var i = 0; i < arr.length; i++) {
    var q = arr[i];
    if (forbid && vcxForbidden(b, q % N, (q / N) | 0)) continue;
    if (vcxFiveReal(b, q, c)) out.push(q);
  }
  if (anchored) b[ay][ax] = 0;
  return out;
}

var VCX_PAT_DEAD = 0, VCX_PAT_OL = 1, VCX_PAT_B1 = 2, VCX_PAT_F1 = 3, VCX_PAT_B2 = 4,
    VCX_PAT_F2 = 5, VCX_PAT_F2A = 6, VCX_PAT_F2B = 7, VCX_PAT_B3 = 8, VCX_PAT_B3S = 9,
    VCX_PAT_F3 = 10, VCX_PAT_F3S = 11, VCX_PAT_B4 = 12, VCX_PAT_B4S = 13, VCX_PAT_F4 = 14,
    VCX_PAT_F5 = 15;

var VCX_P4_NONE = 0, VCX_P4_FORBID = 4, VCX_P4_FIVE = 5, VCX_P4_BFLEX4 = 13;
var VCX_PAT_MEMO = new Map();

function vcxLineOf(b, x, y, d) {
  var a = [], k;
  if (d === 0) { for (k = 0; k < N; k++) a.push(b[y][k]); return { a: a, m: x }; }
  if (d === 1) { for (k = 0; k < N; k++) a.push(b[k][x]); return { a: a, m: y }; }
  if (d === 2) {
    var sx = x, sy = y;
    while (sx > 0 && sy > 0) { sx--; sy--; }
    while (sx < N && sy < N) { a.push(b[sy][sx]); sx++; sy++; }
    return { a: a, m: x - (sx - a.length) };
  }
  var tx = x, ty = y;
  while (tx > 0 && ty < N - 1) { tx--; ty++; }
  while (tx < N && ty >= 0) { a.push(b[ty][tx]); tx++; ty--; }
  return { a: a, m: x - (tx - a.length) };
}

var VCX_LINE_HALF = 5;

function vcxLinePat(line, m) {
  var win = [];
  for (var j = -VCX_LINE_HALF; j <= VCX_LINE_HALF; j++) {
    var idx = m + j;
    win.push(idx >= 0 && idx < line.length ? line[idx] : 2);
  }
  return vcxLinePatWin(win);
}

function vcxLinePatWin(win) {
  var key = win.join('');
  var hit = VCX_PAT_MEMO.get(key);
  if (hit !== undefined) return hit;
  var L = win.length, realLen = 1, fullLen = 1, inc = 1, start = 5, end = 5, i, j, p;
  for (i = 4; i >= 0; i--) {
    if (win[i] === 1) { if (inc) realLen++; }
    else if (win[i] === 2) break;
    else inc = 0;
    fullLen++; start = i;
  }
  inc = 1;
  for (i = 6; i < L; i++) {
    if (win[i] === 1) { if (inc) realLen++; }
    else if (win[i] === 2) break;
    else inc = 0;
    fullLen++; end = i;
  }
  if (realLen >= 6) p = VCX_PAT_OL;
  else if (realLen >= 5) p = VCX_PAT_F5;
  else if (fullLen < 5) p = VCX_PAT_DEAD;
  else {
    var cnt = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    var f5a = -1, f5b = -1;
    for (i = start; i <= end; i++) {
      if (win[i] !== 0) continue;
      win[i] = 1;
      var w2 = [];
      for (j = -VCX_LINE_HALF; j <= VCX_LINE_HALF; j++) {
        var t = i + j;
        w2.push(t >= 0 && t < L ? win[t] : 2);
      }
      var sp = vcxLinePatWin(w2);
      win[i] = 0;
      if (sp === VCX_PAT_F5) { if (f5a < 0) f5a = i; else if (f5b < 0) f5b = i; }
      cnt[sp]++;
    }
    if (cnt[VCX_PAT_F5] >= 2) {
      p = VCX_PAT_F4;
      if (f5b >= 0 && f5b - f5a < 5) p = VCX_PAT_OL;
    } else if (cnt[VCX_PAT_F5] === 1) {
      win[f5a] = 2;
      p = vcxLinePatWin(win) >= VCX_PAT_B3 ? VCX_PAT_B4S : VCX_PAT_B4;
      win[f5a] = 0;
    }
    else if (cnt[VCX_PAT_F4] >= 2) p = VCX_PAT_F3S;
    else if (cnt[VCX_PAT_F4]) p = VCX_PAT_F3;
    else if (cnt[VCX_PAT_B4S]) p = VCX_PAT_B3S;
    else if (cnt[VCX_PAT_B4]) p = VCX_PAT_B3;
    else if (cnt[VCX_PAT_F3S] + cnt[VCX_PAT_F3] >= 4) p = VCX_PAT_F2B;
    else if (cnt[VCX_PAT_F3S] + cnt[VCX_PAT_F3] >= 3) p = VCX_PAT_F2A;
    else if (cnt[VCX_PAT_F3S] + cnt[VCX_PAT_F3]) p = VCX_PAT_F2;
    else if (cnt[VCX_PAT_B3S] + cnt[VCX_PAT_B3]) p = VCX_PAT_B2;
    else if (cnt[VCX_PAT_F2B] + cnt[VCX_PAT_F2A] + cnt[VCX_PAT_F2]) p = VCX_PAT_F1;
    else if (cnt[VCX_PAT_B2]) p = VCX_PAT_B1;
    else p = VCX_PAT_DEAD;
  }
  VCX_PAT_MEMO.set(key, p);
  return p;
}

function vcxFused4(pats) {
  var nF5 = 0, nOL = 0, nB4 = 0, nF4 = 0, nF3 = 0;
  for (var d = 0; d < 4; d++) {
    var p = pats[d];
    if (p === VCX_PAT_F5) nF5++;
    else if (p === VCX_PAT_OL) nOL++;
    else if (p === VCX_PAT_B4 || p === VCX_PAT_B4S) nB4++;
    else if (p === VCX_PAT_F4) nF4++;
    else if (p === VCX_PAT_F3 || p === VCX_PAT_F3S) nF3++;
  }
  if (nF5) return VCX_P4_FIVE;
  if (nOL) return VCX_P4_FORBID;
  if (nB4 + nF4 >= 2) return VCX_P4_FORBID;
  if (nF3 >= 2) return VCX_P4_FORBID;
  if (nF4) return VCX_P4_BFLEX4;
  return VCX_P4_NONE;
}

function vcxForbidden(b, x, y) {
  var VCXDIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  b[y][x] = 1;
  var pats = [];
  for (var d = 0; d < 4; d++) {
    var ln = vcxLineOf(b, x, y, d);
    pats.push(vcxLinePat(ln.a, ln.m));
  }
  b[y][x] = 0;
  var nF5 = 0, nOL = 0, fours = 0, threes = [];
  for (d = 0; d < 4; d++) {
    var p = pats[d];
    if (p === VCX_PAT_F5) nF5++;
    else if (p === VCX_PAT_OL) nOL++;
    else if (p >= VCX_PAT_B4) fours++;
    else if (p === VCX_PAT_F3 || p === VCX_PAT_F3S) threes.push(d);
  }
  if (nF5) return false;
  if (nOL) return true;
  if (fours >= 2) return true;
  if (threes.length < 2) return false;

  var win3 = 0;
  b[y][x] = 1;
  for (var t = 0; t < threes.length && win3 < 2; t++) {
    var dd = threes[t], dx = VCXDIR[dd][0], dy = VCXDIR[dd][1];
    for (var sg = -1; sg <= 1; sg += 2) {
      var hit = false;
      for (var k = 1; k <= 4; k++) {
        var px = x + dx * k * sg, py = y + dy * k * sg;
        if (px < 0 || py < 0 || px >= N || py >= N) break;
        var v = b[py][px];
        if (v === 2) break;
        if (v === 0) {
          b[py][px] = 1;
          var ln2 = vcxLineOf(b, px, py, dd);
          var pd = vcxLinePat(ln2.a, ln2.m);
          var patsE = [];
          for (var q = 0; q < 4; q++) {
            var le = vcxLineOf(b, px, py, q);
            patsE.push(vcxLinePat(le.a, le.m));
          }
          var f4 = vcxFused4(patsE);
          var ok = f4 === VCX_P4_BFLEX4 || pd === VCX_PAT_F5;
          if (!ok && f4 === VCX_P4_FORBID && pd === VCX_PAT_F4) {
            b[py][px] = 0;
            ok = !vcxForbidden(b, px, py);
            b[py][px] = 1;
          }
          b[py][px] = 0;
          hit = ok;
          break;
        }

      }
      if (hit) { win3++; break; }
    }
  }
  b[y][x] = 0;
  return win3 >= 2;
}

function vcxVcfTry(b, mv, atk, dLeft) {
  var def = 3 - atk, line = null;
  b[mv.y][mv.x] = atk;
  if (!vcxDefCanFive(b, def)) {
    if (mv.live) {
      var q0 = mv.threats[0], q1 = mv.threats[1];

      if (VCX_FORBID && def === 1) {
        var f0 = vcxForbidden(b, q0 % N, (q0 / N) | 0), f1 = vcxForbidden(b, q1 % N, (q1 / N) | 0);
        if (f0 && f1) { b[mv.y][mv.x] = 0; return null; }
        if (f0) { var tq = q0; q0 = q1; q1 = tq; }
      }
      line = [{ x: mv.x, y: mv.y, c: atk },
              { x: q0 % N, y: (q0 / N) | 0, c: def },
              { x: q1 % N, y: (q1 / N) | 0, c: atk }];
    } else {

      var qx = mv.q % N, qy = (mv.q / N) | 0;

      if (VCX_FORBID && def === 1 && vcxForbidden(b, qx, qy)) { b[mv.y][mv.x] = 0; return null; }
      b[qy][qx] = def;
      var sub = vcxVcfLoop(b, atk, dLeft - 1, 0, 1);
      b[qy][qx] = 0;
      if (sub) line = [{ x: mv.x, y: mv.y, c: atk },
                       { x: qx, y: qy, c: def }].concat(sub);
    }
  }
  b[mv.y][mv.x] = 0;
  return line;
}

function vcxVcfLoop(b, atk, dLeft, skip, mod) {
  if (dLeft <= 0 || vcxUsed > VCX_BUDGET) return null;
  var cands = [], liveFour = null;
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x] || !vcxNearStone(b, x, y)) continue;
    if (VCX_FORBID && atk === 1 && vcxForbidden(b, x, y)) continue;
    var a = vcxAnalyze(b, x, y, atk);
    if (a.win) return [{ x: x, y: y, c: atk }];
    var th = vcxRealThreats(b, a.threats, atk, x, y);
    if (th.length >= 2) { if (!liveFour) liveFour = { live: true, x: x, y: y, threats: th }; }
    else if (th.length === 1) cands.push({ live: false, x: x, y: y, q: th[0] });
  }
  var tries = [];
  if (liveFour) tries.push(liveFour);
  for (var i = 0; i < cands.length; i++) tries.push(cands[i]);
  for (var t = (skip || 0); t < tries.length; t += (mod || 1)) {
    var line = vcxVcfTry(b, tries[t], atk, dLeft);
    if (line) return line;
    if (vcxUsed > VCX_BUDGET) return null;
  }
  return null;
}

function vcxVctCands(b, atk, atkMax) {
  var fours = [], threes = [];
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (b[y][x] || !vcxNearStone(b, x, y)) continue;
    if (VCX_FORBID && atk === 1 && vcxForbidden(b, x, y)) continue;
    var a = vcxAnalyze(b, x, y, atk);
    if (a.win) return [{ x: x, y: y, w: 3, threats: [] }];
    var th = vcxRealThreats(b, a.threats, atk, x, y);
    if (th.length >= 2) fours.unshift({ x: x, y: y, w: 2, threats: th });
    else if (th.length === 1) fours.push({ x: x, y: y, w: 1, threats: th });
    else {
      var live = false;
      b[y][x] = atk;
      for (var d = 0; d < 4 && !live; d++)
        for (var k = -4; k <= 4 && !live; k++) {
          if (k === 0) continue;
          var qx = x + DIR[d][0] * k, qy = y + DIR[d][1] * k;
          if (qx < 0 || qy < 0 || qx >= N || qy >= N || b[qy][qx]) continue;
          var a3 = vcxAnalyze(b, qx, qy, atk);
          if (vcxRealThreats(b, a3.threats, atk, qx, qy).length >= 2) live = true;
        }
      b[y][x] = 0;
      if (live) threes.push({ x: x, y: y, w: 0, threats: [] });
    }
  }

  return fours.concat(threes.slice(0, atkMax));
}

function vcxVctTry(b, mv, atk, dLeft) {
  var def = 3 - atk, line = null;
  if (mv.w === 3) return [{ x: mv.x, y: mv.y, c: atk }];
  b[mv.y][mv.x] = atk;
  if (mv.w === 2) {
    if (!vcxDefCanFive(b, def)) {
      var q0 = mv.threats[0], q1 = mv.threats[1];

      if (VCX_FORBID && def === 1) {
        var g0 = vcxForbidden(b, q0 % N, (q0 / N) | 0), g1 = vcxForbidden(b, q1 % N, (q1 / N) | 0);
        if (g0 && g1) { b[mv.y][mv.x] = 0; return null; }
        if (g0) { var tq2 = q0; q0 = q1; q1 = tq2; }
      }
      line = [{ x: mv.x, y: mv.y, c: atk },
              { x: q0 % N, y: (q0 / N) | 0, c: def },
              { x: q1 % N, y: (q1 / N) | 0, c: atk }];
    }
  } else if (mv.w === 1) {
    if (!vcxDefCanFive(b, def)) {
      var qx = mv.threats[0] % N, qy = (mv.threats[0] / N) | 0;

      if (VCX_FORBID && def === 1 && vcxForbidden(b, qx, qy)) { b[mv.y][mv.x] = 0; return null; }
      b[qy][qx] = def;
      var sub = vcxVctLoop(b, atk, dLeft - 1, 0, 1);
      b[qy][qx] = 0;
      if (sub) line = [{ x: mv.x, y: mv.y, c: atk }, { x: qx, y: qy, c: def }].concat(sub);
    }
  } else {
    if (!vcxDefCanFive(b, def)) {
      var replies = vcxDefReplies(b, mv.x, mv.y, atk);
      var allLose = replies.length > 0, best = null;
      for (var r = 0; r < replies.length; r++) {
        var rp = replies[r];
        b[rp.y][rp.x] = def;
        var sub2 = vcxVctLoop(b, atk, dLeft - 1, 0, 1);
        b[rp.y][rp.x] = 0;
        if (!sub2) { allLose = false; break; }
        if (!best) best = { rp: rp, sub: sub2 };
        if (vcxUsed > VCX_BUDGET) break;
      }
      if (allLose && best)
        line = [{ x: mv.x, y: mv.y, c: atk },
                { x: best.rp.x, y: best.rp.y, c: def }].concat(best.sub);
    }
  }
  b[mv.y][mv.x] = 0;
  return line;
}

function vcxVctLoop(b, atk, dLeft, skip, mod) {
  if (dLeft <= 0 || vcxUsed > VCX_BUDGET) return null;
  var cands = vcxVctCands(b, atk, VCX_VCT_ATK_MAX);
  for (var i = (skip || 0); i < cands.length; i += (mod || 1)) {
    if (vcxUsed > VCX_BUDGET) return null;
    var line = vcxVctTry(b, cands[i], atk, dLeft);
    if (line) return line;
  }
  return null;
}

function vcxDefReplies(b, px, py, atk) {
  var def = 3 - atk, set = {}, list = [];
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]];
  for (var d = 0; d < 4; d++)
    for (var k = -4; k <= 4; k++) {
      if (k === 0) continue;
      var nx = px + DIR[d][0] * k, ny = py + DIR[d][1] * k;
      if (nx < 0 || ny < 0 || nx >= N || ny >= N || b[ny][nx]) continue;
      var key = ny * N + nx;
      if (set[key]) continue;
      set[key] = 1;
      var aA = vcxAnalyze(b, nx, ny, atk);
      var mustBlock = aA.win || vcxRealThreats(b, aA.threats, atk, nx, ny).length >= 2;
      var counter = false;
      if (!mustBlock) {
        var aD = vcxAnalyze(b, nx, ny, def);
        counter = aD.win || vcxRealThreats(b, aD.threats, def, nx, ny).length >= 1;
      }
      if (!mustBlock && !counter) continue;

      if (VCX_FORBID && def === 1 && vcxForbidden(b, nx, ny)) continue;
      list.push({ x: nx, y: ny, w: counter ? 0 : 1, d: Math.max(Math.abs(nx - px), Math.abs(ny - py)) });
    }
  list.sort(function (a, c) { return (a.w - c.w) || (a.d - c.d); });
  return list;
}

function vcxId(loopFn, b, atk, d0, dMax) {
  for (var d = d0; d <= dMax; d++) {
    var line = loopFn(b, atk, d, 0, 1);
    if (line) return line;
    if (vcxUsed > VCX_BUDGET) return null;
  }
  return null;
}

function vcxAudit(b0, line, renju, ex1, ex2, atk) {
  if (!line || !line.length) return false;
  var tb = b0.map(function (row) { return row.slice(); });
  var expect = atk;
  for (var i = 0; i < line.length; i++) {
    var m = line[i];
    if (!m || m.x < 0 || m.y < 0 || m.x >= N || m.y >= N) return false;
    if (m.c !== expect) return false;
    if (tb[m.y][m.x] !== 0) return false;
    if (renju && m.c === 1 && vcxForbidden(tb, m.x, m.y)) return false;
    tb[m.y][m.x] = m.c;
    expect = 3 - expect;
  }
  var last = line[line.length - 1];
  if (last.c !== atk) return false;

  var need = (last.c === 1) ? ex1 : ex2;
  var DIR = [[1, 0], [0, 1], [1, 1], [1, -1]], hit = false;
  for (var d = 0; d < 4 && !hit; d++) {
    var dx = DIR[d][0], dy = DIR[d][1];
    for (var k = -4; k <= 0; k++) {
      var x0 = last.x + dx * k, y0 = last.y + dy * k, xe = x0 + dx * 4, ye = y0 + dy * 4;
      if (x0 < 0 || y0 < 0 || xe < 0 || ye < 0 || x0 >= N || y0 >= N || xe >= N || ye >= N) continue;
      var full = true;
      for (var m2 = 0; m2 < 5; m2++) if (tb[y0 + dy * m2][x0 + dx * m2] !== last.c) { full = false; break; }
      if (full) { hit = true; break; }
    }
  }
  if (!hit) return false;
  if (need) {
    var best = 1;
    for (var d2 = 0; d2 < 4; d2++) {
      var rx = DIR[d2][0], ry = DIR[d2][1], r0 = 1, s2;
      for (s2 = 1; s2 < N; s2++) { var ax = last.x + rx * s2, ay = last.y + ry * s2; if (ax < 0 || ay < 0 || ax >= N || ay >= N || tb[ay][ax] !== last.c) break; r0++; }
      for (s2 = 1; s2 < N; s2++) { var bx = last.x - rx * s2, by = last.y - ry * s2; if (bx < 0 || by < 0 || bx >= N || by >= N || tb[by][bx] !== last.c) break; r0++; }
      if (r0 > best) best = r0;
    }
    if (best !== 5) return false;
  }
  return true;
}

function vcxSolve(b, rule, mode, atkSel) {
  mode = mode || 'auto';
  var total = 0;
  for (var i = 0; i < N; i++) for (var j = 0; j < N; j++) if (b[i][j]) total++;
  if (total === 0) return null;
  var toMove = (total % 2 === 0) ? 1 : 2;
  if (atkSel && atkSel !== toMove) return null;
  var side = atkSel || toMove;
  var renju = (rule === 2);
  VCX_FORBID = (renju && side === 1);
  VCX_EXACT_1 = exactFiveFor(rule, 1);
  VCX_EXACT_2 = exactFiveFor(rule, 2);
  vcxUsed = 0;
  if (mode !== 'vct') {
    var tmp = b.map(function (row) { return row.slice(); });
    var line = vcxId(vcxVcfLoop, tmp, side, 2, VCX_VCF_DEPTH);

    if (line && line.length && vcxAudit(b, line, renju, VCX_EXACT_1, VCX_EXACT_2, side))
      return { kind: 'VCF', line: line };
  }
  if (mode !== 'vcf' && vcxUsed <= VCX_BUDGET) {
    var tmp2 = b.map(function (row) { return row.slice(); });
    var line2 = vcxId(vcxVctLoop, tmp2, side, 2, VCX_VCT_DEPTH);
    if (line2 && line2.length && vcxAudit(b, line2, renju, VCX_EXACT_1, VCX_EXACT_2, side))
      return { kind: 'VCT', line: line2 };
  }
  return null;
}

function vcxSolveAsync(b, rule, mode) {
  var atkSel = arguments.length > 3 ? arguments[3] : 0;
  var tOutArg = arguments.length > 4 ? arguments[4] : 0;
  mode = mode || 'auto';
  return new Promise(function (resolve) {
    var total = 0;
    for (var i = 0; i < N; i++) for (var j = 0; j < N; j++) if (b[i][j]) total++;
    if (total === 0) { resolve(null); return; }
    var toMove = (total % 2 === 0) ? 1 : 2;

    if (atkSel && atkSel !== toMove) { resolve(null); return; }
    var side = atkSel || toMove;
    var rj = (rule === 2 && side === 1);
    VCX_FORBID = rj;
    var ex1 = exactFiveFor(rule, 1), ex2 = exactFiveFor(rule, 2);
    VCX_EXACT_1 = ex1; VCX_EXACT_2 = ex2;
    var tOut = tOutArg || ((mode === 'auto') ? VCX_WORKER_TIMEOUT : VCX_WORKER_DEEP);
    var nCore = Math.min(4, Math.max(2, (typeof navigator !== 'undefined' && navigator.hardwareConcurrency) || 2));
    var src = 'var N=' + N + ',VCX_BUDGET=' + VCX_BUDGET + ',VCX_VCF_DEPTH=' + VCX_VCF_DEPTH +
              ',VCX_VCT_DEPTH=' + VCX_VCT_DEPTH + ',VCX_VCT_ATK_MAX=' + VCX_VCT_ATK_MAX +
              ',VCX_FORBID=' + (rj ? 'true' : 'false') +
              ',VCX_EXACT_1=' + (ex1 ? 'true' : 'false') +
              ',VCX_EXACT_2=' + (ex2 ? 'true' : 'false') +
              ',vcxUsed=0;\n' +

              'var VCX_PAT_DEAD=0,VCX_PAT_OL=1,VCX_PAT_B1=2,VCX_PAT_F1=3,VCX_PAT_B2=4,' +
              'VCX_PAT_F2=5,VCX_PAT_F2A=6,VCX_PAT_F2B=7,VCX_PAT_B3=8,VCX_PAT_B3S=9,' +
              'VCX_PAT_F3=10,VCX_PAT_F3S=11,VCX_PAT_B4=12,VCX_PAT_B4S=13,VCX_PAT_F4=14,' +
              'VCX_PAT_F5=15,VCX_P4_NONE=0,VCX_P4_FORBID=4,VCX_P4_FIVE=5,VCX_P4_BFLEX4=13,' +
              'VCX_PAT_MEMO=new Map();\n' +

              [vcxAnalyze, vcxDefCanFive, vcxNearStone, vcxOverlineAt, vcxRealThreats,
               vcxRunLenAt, vcxFiveReal, vcxAudit,
               vcxLineOf, vcxLinePat, vcxFused4, vcxForbidden, vcxVcfTry, vcxVcfLoop,
               vcxVctCands, vcxVctTry, vcxVctLoop, vcxDefReplies,
               exactFiveFor].map(function (f) { return f.toString(); }).join('\n') +
              '\n;onmessage=function(e){var d=e.data,atk=d.atk,vcxUsed=0;' +

              'var b0=d.board.map(function(r){return r.slice();});' +
              'var b=b0.map(function(r){return r.slice();});' +
              'VCX_FORBID=!!d.forbid;VCX_EXACT_1=!!d.ex1;VCX_EXACT_2=!!d.ex2;' +
              'var line=null;try{' +
              'if(d.task==="vcf"){for(var dd=2;dd<=' + VCX_VCF_DEPTH + ';dd++){line=vcxVcfLoop(b,atk,dd,d.skip,d.mod);if(line)break;}}' +
              'else{for(var dd2=2;dd2<=' + VCX_VCT_DEPTH + ';dd2++){line=vcxVctLoop(b,atk,dd2,d.skip,d.mod);if(line)break;}}' +
              '}catch(err){line=null;}' +

              'if(line&&line.length&&!vcxAudit(b0,line,!!d.forbid,!!d.ex1,!!d.ex2,atk))line=null;' +
              'postMessage({task:d.task,line:line||null,used:vcxUsed});};';
    var workers = [], done = false, got = 0, expect = 0, fallenBack = false;
    function finish(res) {
      if (done) return;
      done = true;
      workers.forEach(function (w) { try { w.terminate(); } catch (e) {} });
      resolve(res);
    }
    var timer = setTimeout(function () { finish(null); }, tOut);
    function settleOne() {
      got++;
      if (got >= expect && !done) { clearTimeout(timer); finish(null); }
    }
    try {
      var blob = new Blob([src], { type: 'application/javascript' });
      var url = URL.createObjectURL(blob);
      var tasks = [];
      if (mode !== 'vct') {
        if (mode === 'vcf') {
          for (var v = 0; v < nCore; v++) tasks.push({ task: 'vcf', skip: v, mod: nCore });
        } else {
          tasks.push({ task: 'vcf', skip: 0, mod: 1 });
        }
      }
      if (mode !== 'vcf') {
        var nw = (mode === 'vct') ? nCore : nCore - 1;
        for (var w = 0; w < Math.max(1, nw); w++) tasks.push({ task: 'vct', skip: w, mod: Math.max(1, nw) });
      }
      expect = tasks.length;
      tasks.forEach(function (t) {
        var wk = new Worker(url);
        wk.onmessage = function (ev) {
          if (done) return;
          var r = ev.data;
          if (r && r.line && r.line.length) {
            clearTimeout(timer);
            finish({ kind: r.task.toUpperCase(), line: r.line });
            return;
          }
          settleOne();
        };
        wk.onerror = function () { settleOne(); };
        wk.postMessage({ task: t.task, skip: t.skip, mod: t.mod, atk: side,
                         forbid: rj,
                         ex1: ex1, ex2: ex2,
                         board: b.map(function (row) { return row.slice(); }) });
        workers.push(wk);
      });
    } catch (e) {
      if (fallenBack) return;
      fallenBack = true;
      clearTimeout(timer);
      finish(vcxSolve(b, rule, mode, atkSel));
    }
  });
}

function fwdFindUi() {
  var k = G.fwd.kind || '';
  if (els.btn_fwd_vcf) els.btn_fwd_vcf.classList.toggle('find-on', k === 'VCF');
  if (els.btn_fwd_vct) els.btn_fwd_vct.classList.toggle('find-on', k === 'VCT');
}

async function fwdTryVcx(b, kind, budgetMs) {
  var bb = b.map(function (row) { return row.slice(); });
  var k = (kind === 'auto') ? 'auto' : String(kind).toLowerCase();
  var r = await vcxSolveAsync(bb, engineRule(), k, G.fwd.atk, budgetMs);
  return (r && r.line && r.line.length) ? r : null;
}

function fwdVcxMarks(b, line, startIdx) {
  var marks = [];
  if (!line || !line.length) return marks;
  var t = b.map(function (row) { return row.slice(); });
  var DIRS = [[1, 0], [0, 1], [1, 1], [1, -1]];

  var atk = (line[0] && line[0].c) || G.fwd.atk || 0;
  for (var i = 0; i < line.length; i++) {
    var m = line[i];
    if (m.y < 0 || m.y >= N || m.x < 0 || m.x >= N) continue;
    t[m.y][m.x] = m.c;
    if (atk && m.c !== atk) { marks.push({ i: startIdx + i, x: m.x, y: m.y, c: m.c, t: 0 }); continue; }
    var best = 0;
    for (var d = 0; d < 4; d++) {
      var dx = DIRS[d][0], dy = DIRS[d][1], run = 1;
      for (var s = 1; s < 6; s++) { var y1 = m.y + dy * s, x1 = m.x + dx * s; if (y1 < 0 || y1 >= N || x1 < 0 || x1 >= N || t[y1][x1] !== m.c) break; run++; }
      for (var s2 = 1; s2 < 6; s2++) { var y2 = m.y - dy * s2, x2 = m.x - dx * s2; if (y2 < 0 || y2 >= N || x2 < 0 || x2 >= N || t[y2][x2] !== m.c) break; run++; }
      if (run > best) best = run;
    }
    if (best < 3) continue;
    marks.push({ i: startIdx + i, x: m.x, y: m.y, c: m.c, t: Math.min(5, best) });
  }
  return marks;
}

function fwdAdoptVcx(b, vcx, from) {
  G.fwd.kind = vcx.kind;
  G.fwd.vcxAt = from;
  var bb = b.map(function (row) { return row.slice(); });
  var cut = vcx.line.length;
  for (var i = 0; i < vcx.line.length; i++) {
    var m = vcx.line[i];
    if (bb[m.y] && !bb[m.y][m.x]) bb[m.y][m.x] = m.c;
    if (winCheck(bb, m.x, m.y, m.c)) { cut = i + 1; break; }
  }
  var line = vcx.line.slice(0, cut);
  G.fwd.vcxMarks = fwdVcxMarks(b, line, from);
  for (var j = 0; j < line.length; j++) G.fwd.line.push(line[j]);
}

async function fwdFind(kind) {
  if (RV_MODE || G.review || G.over) return false;
  if (!G.fwd.on) {
    G.fwd.on = true;
    if (els.btn_fwd) els.btn_fwd.classList.add('on');
    fwdQuietAi();
  }
  G.fwd.wantVcx = true;
  G.fwd.want = kind;
  G.fwd.want2 = (kind === 'VCF') ? 'VCT' : 'VCF';
  G.fwd.kind = kind;
  fwdFindUi();
  await fwdRun();
  return !!(G.fwd.line && G.fwd.line.length);
}

function visVcArm() {
  if (RV_MODE || G.review || G.over || G.fwd.busy) return;
  var nb = 0, nw = 0;
  for (var ai = 0; ai < N; ai++) for (var aj = 0; aj < N; aj++) {
    if (G.board[ai][aj] === 1) nb++; else if (G.board[ai][aj] === 2) nw++;
  }
  G.fwd.atk = (nb > nw) ? 1 : (nw > nb ? 2 : 0);
  fwdAtkUi();
  if (els.fwdMsg) els.fwdMsg.textContent = T('visVcArm');
}

function vcxPopShow(text) {
  if (!els.vcxPop) return;
  if (els.vcxPopBody) els.vcxPopBody.textContent = text || '';
  els.vcxPop.hidden = false;
}

function fwdClearMarks() {
  G.fwd.gen++;
  if (G.fwd.timer) { clearTimeout(G.fwd.timer); G.fwd.timer = 0; }
  fwdHoverCancel();
  G.fwd.busy = false; G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1;
  G.fwd.committed = -1; G.fwd.hold = false; G.fwd.sel = -1; G.fwd.kind = '';
  G.fwd.vcxAt = -1; G.fwd.vcxMarks = [];
  fwdFindUi(); fwdOkUI();
  renderFwdSeq(); paint();
}

function clearAllMarks() {
  fwdClearMarks();
  anaReset();
  G.ana.defCells = null;
  G.ana.autoDefend = false;
  try { tellHost({ type: 'balance', on: false }); } catch (e) {}
  paint();
  toast(T('markCleared'));
}

function fwdAtkUi() {
  if (els.fwdLgB) els.fwdLgB.classList.toggle('sel', G.fwd.atk === 1);
  if (els.fwdLgW) els.fwdLgW.classList.toggle('sel', G.fwd.atk === 2);
}

function fwdToggle() {
  if (G.fwd.on) {
    if (G.fwd.hold) { G.fwd.hold = false; G.fwd.committed = -1; G.fwd.sel = -1; fwdRun(); return; }
    fwdOff(); return;
  }
  if (G.over) { toast(T('over')); return; }
  if (RV_MODE || G.review) return;

  anaSolo('fwd');
  G.fwd.wantVcx = false; G.fwd.want = ''; G.fwd.want2 = '';
  G.fwd.on = true;
  if (els.btn_fwd) els.btn_fwd.classList.add('on');
  fwdQuietAi();
  fwdRun();
}

function fwdQuietAi() {

  if (linkSessionOn()) return;
  if (!S.aiB && !S.aiW) { if (G.busy) { G.fwd.hadBusy = true; S.paused = true; save(); refreshUI(); } return; }
  G.fwd.prevAi = { b: !!S.aiB, w: !!S.aiW };
  setAiSides(false, false);
  if (els.ai_side_b) els.ai_side_b.classList.toggle('on', false);
  if (els.ai_side_w) els.ai_side_w.classList.toggle('on', false);
  if (G.busy) { G.fwd.hadBusy = true; S.paused = true; }
  save(); refreshUI();
  toast(T('fwdAiOff'));
}

function evalQuietAi() {

  if (!linkSessionOn() && (S.aiB || S.aiW)) {
    setAiSides(false, false);
    if (els.ai_side_b) els.ai_side_b.classList.toggle('on', false);
    if (els.ai_side_w) els.ai_side_w.classList.toggle('on', false);
    save(); refreshUI();
    toast(T('fwdAiOff'));
  }
  if (G.busy) gAiGen++;
}

function aiStandDown() {
  evalQuietAi();
  try { LocalAI.stopLane('main'); } catch (e) {}
  try { LocalAI.stopLane('sub'); } catch (e) {}
  try { LocalAI.stopLane('fwd'); } catch (e) {}
  if (G.busy) { gAiGen++; G.busy = false; G.think = []; }
  try { refreshUI(); } catch (e) {}
}

function coachPauseByAiVsAi() {
  if (!aiVsAi()) return false;
  clearCoach();
  return true;
}

var SIDE_FLIP_N = 3, SIDE_FLIP_WIN_MS = 1600, SIDE_SETTLE_MS = 550;
var sideFlips = [];
function noteDisrupt() {
  var now = Date.now();
  sideFlips.push(now);
  while (sideFlips.length && now - sideFlips[0] > SIDE_FLIP_WIN_MS) sideFlips.shift();
  if (G.sideSettle) { sideSettleArm(); return true; }
  if (sideFlips.length < SIDE_FLIP_N) return false;
  sideFlips.length = 0;
  engineHardReconnect();
  return true;
}
function noteSideSwitch() { return noteDisrupt(); }

function noteRestartSpam() { return noteDisrupt(); }

function engineHardReconnect() {
  G.sideSettleWasBusy = !!G.busy;
  G.sideSettle = true;
  gAiGen++;
  G.think = [];
  clearHeat(); clearCoach();
  LocalAI.restart();
  setStat(null, T('offline'));
  refreshUI();
  sideSettleArm();
}
function sideSettleArm() {
  if (G.sideSettleT) clearTimeout(G.sideSettleT);
  G.sideSettleT = setTimeout(function () {
    G.sideSettleT = 0;
    G.sideSettle = false;
    if (G.sideSettleWasBusy) G.busy = false;
    LocalAI.boot();
    refreshUI();
    if (RV_MODE || G.review || G.over || openActive()) return;

    if (linkSessionOn()) return;
    if (S.mode === 'pve' && !S.paused && isAiColor(curColor())) {
      G.reconBoost = true;
      aiMove();
    } else if (S.coach && S.mode !== 'place' && S.mode !== 'endgame') {
      refreshCoach().then(paint);
    }
  }, SIDE_SETTLE_MS);
}

function fwdRestoreAi() {
  if (G.fwd.hadBusy) { G.fwd.hadBusy = false; S.paused = false; }
  var p = G.fwd.prevAi; G.fwd.prevAi = null;
  if ((p && (p.b || p.w)) && !S.aiB && !S.aiW) {
    setAiSides(p.b, p.w);
    if (els.ai_side_b) els.ai_side_b.classList.toggle('on', !!p.b);
    if (els.ai_side_w) els.ai_side_w.classList.toggle('on', !!p.w);
    refreshUI();
  }
}
function fwdOff() {
  G.fwd.gen++;
  if (G.fwd.timer) { clearTimeout(G.fwd.timer); G.fwd.timer = 0; }
  fwdHoverCancel();
  G.fwd.on = false; G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1; G.fwd.busy = false;
  G.fwd.committed = -1; G.fwd.hold = false; G.fwd.sel = -1; G.fwd.kind = '';

  G.fwd.wantVcx = false; G.fwd.want = ''; G.fwd.want2 = '';
  G.fwd.vcxAt = -1; G.fwd.vcxMarks = [];
  fwdFindUi();
  if (els.btn_fwd) els.btn_fwd.classList.remove('on');
  fwdRestoreAi();
  fwdOkUI();
  renderFwdSeq(); paint();
}

function fwdQueue() {
  if (!G.fwd.on || G.fwd.hold) return;
  if (G.fwd.timer) clearTimeout(G.fwd.timer);
  G.fwd.timer = setTimeout(function () {
    G.fwd.timer = 0;
    if (G.fwd.on && !G.fwd.hold && !G.over) fwdRun();
  }, 300);
}

async function fwdRun() {
  if (RV_MODE || G.review || G.over) return;
  var gen = ++G.fwd.gen;
  if (G.fwd.timer) { clearTimeout(G.fwd.timer); G.fwd.timer = 0; }
  fwdHoverCancel();

  var wantVcx = !!G.fwd.wantVcx;
  var wantA = wantVcx ? (G.fwd.want || 'VCF') : '';
  var wantB = wantVcx ? (G.fwd.want2 || (wantA === 'VCF' ? 'VCT' : 'VCF')) : '';
  G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1; G.fwd.busy = true;
  G.fwd.committed = -1; G.fwd.hold = false; G.fwd.sel = -1;
  G.fwd.vcxAt = -1; G.fwd.vcxMarks = [];
  G.fwd.kind = wantVcx ? wantA : '';
  fwdFindUi();
  fwdOkUI();
  var baseMoves = G.moves.length;
  G.fwd.base = baseMoves;
  var b = G.board.map(function (row) { return row.slice(); });
  function fwdCount() {
    var t = 0;
    for (var ti = 0; ti < N; ti++) for (var tj = 0; tj < N; tj++) if (b[ti][tj]) t++;
    return t;
  }
  function fwdSide() { return (fwdCount() % 2 === 0) ? 1 : 2; }

  var baseStones = fwdCount();
  var maxSteps = N * N - baseStones;
  var atkFix = G.fwd.atk || fwdSide();

  var thinkMs = Math.max(300, S.turnMs || 2000);
  var msg = els.fwdMsg;
  function vcxHitText(kind, n, atkC) {
    return T(kind === 'VCF' ? 'fwdVcfHit' : 'fwdVctHit')
      .replace('{n}', String(n)).replace('{c}', T(atkC === 1 ? 'fwdBlack' : 'fwdWhite'));
  }

  if (!wantVcx || fwdSide() === atkFix) {
    if (msg) msg.textContent = wantVcx
      ? T('fwdProbing').replace('{r}', wantA)
      : T('fwdFindRun').replace('{k}', 'VCF/VCT');
    var r1 = await fwdTryVcx(b, wantVcx ? wantA : 'auto', wantVcx ? VCX_WORKER_DEEP : VCX_WORKER_TIMEOUT);
    if (gen !== G.fwd.gen) return;
    if (!r1 && wantVcx) { r1 = await fwdTryVcx(b, wantB, VCX_WORKER_DEEP); if (gen !== G.fwd.gen) return; }
    if (r1) {
      fwdAdoptVcx(b, r1, 0);
      G.fwd.busy = false;
      if (msg) msg.textContent = vcxHitText(r1.kind, r1.line.length, G.fwd.atk || atkFix);
      fwdFindUi(); renderFwdSeq(); paint();
      return;
    }
  }
  G.fwd.kind = wantVcx ? wantA : '';
  fwdFindUi();

  function fwdReportFive() {
    G.fwd.busy = false;

    if (msg) msg.textContent = wantVcx
      ? T('fwdFiveNoVcx').replace('{n}', String(G.fwd.line.length))
        .replace('{c}', T(atkFix === 1 ? 'fwdBlack' : 'fwdWhite'))
      : T('fwdDone').replace('{n}', String(G.fwd.line.length));
    renderFwdSeq(); paint();
  }
  for (var step = 0; step < maxSteps; step++) {
    if (gen !== G.fwd.gen) return;
    if (G.moves.length !== baseMoves) {

      if (!G.fwd.hold) {
        G.fwd.line = []; G.fwd.idx = -1; G.fwd.hover = -1;
        renderFwdSeq();
      }
      G.fwd.busy = false;
      return;
    }

    if (findWinLine(b, engineRule())) { fwdReportFive(); return; }

    var total = 0;
    for (var i = 0; i < N; i++) for (var j = 0; j < N; j++) if (b[i][j]) total++;
    var cc = (total % 2 === 0) ? 1 : 2;

    var op = [], of = [], myFour = 0, quick = null;
    quick = winPoints(b, cc, engineRule());
    if (!quick.length) {
      op = winPoints(b, 3 - cc, engineRule());
      if (!op.length) {
        of = openFourPoints(b, 3 - cc, engineRule());
        if (of.length) myFour = fourPoints(b, cc, engineRule()).length;
      }

    }

    if (wantVcx && step > 0 && cc === atkFix) {
      var rp = await fwdTryVcx(b, wantA, VCX_STEP_TIMEOUT);
      if (gen !== G.fwd.gen) return;
      if (!rp) { rp = await fwdTryVcx(b, wantB, VCX_STEP_TIMEOUT); if (gen !== G.fwd.gen) return; }
      if (rp) {
        var from = G.fwd.line.length;
        fwdAdoptVcx(b, rp, from);
        G.fwd.busy = false;
        if (msg) msg.textContent = T('fwdVcxLater')
          .replace('{k}', String(from)).replace('{r}', rp.kind).replace('{n}', String(rp.line.length));
        fwdFindUi(); renderFwdSeq(); paint();
        return;
      }
    }
    if (step === 0 && msg) {

      var deepMs = Math.max(4000, Math.min(60000, (S.turnMs || 400) * 4));
      var loS = Math.round((deepMs + thinkMs * 8) / 1000);
      var hiS = Math.round((deepMs + thinkMs * 40) / 1000);
      msg.textContent = T('fwdEta').replace('{d}', String(Math.ceil(deepMs / 1000)))
                                  .replace('{a}', String(loS)).replace('{b}', String(hiS));
    } else if (msg) {
      msg.textContent = T('fwdRunning').replace('{k}', String(step + 1));
    }
    var r = null, c = null;
    if (!quick.length) {

      var firstDeep = (step === 0);

      var tms = firstDeep ? Math.max(4000, Math.min(60000, (S.turnMs || 400) * 4)) : thinkMs;
      try {
        r = await LocalAI.analyze({ board: b, moveList: [], matchMs: 600000,
          turnMs: tms, timeUsedMs: 0,
          topN: firstDeep ? Math.max(2, S.nbest || 3) : (of.length ? 4 : 1),
          rule: engineRule(), cid: 'fwd-' + gen + '-' + step, lane: 'fwd', side: cc,

          exclusive: true,
          liveId: LocalAI.nextLiveId(), tag: T('tagFwd') }, tms + 9000);
      } catch (e) { r = null; }
      if (gen !== G.fwd.gen) return;
      var c0 = r && r.candidates && r.candidates[0];
      if (c0 && !(c0.y < 0 || c0.y >= N || c0.x < 0 || c0.x >= N || b[c0.y][c0.x])) c = c0;
    }

    var cands = (r && r.candidates) ? r.candidates.filter(function (q) {
      return q && !(q.y < 0 || q.y >= N || q.x < 0 || q.x >= N || b[q.y][q.x]);
    }) : [];
    var pick = quick.length ? { x: quick[0].x, y: quick[0].y, why: 'win' }
              : mustAnswer(b, cc, cands, op, of, myFour);
    if (!pick && !c) break;
    if (!pick) pick = { x: c.x, y: c.y, why: 'engine' };
    b[pick.y][pick.x] = cc;
    G.fwd.line.push({ x: pick.x, y: pick.y, c: cc });
    renderFwdSeq(); paint();

    if (findWinLine(b, engineRule())) { fwdReportFive(); return; }

  }
  G.fwd.busy = false;

  var boardFull = (G.fwd.line.length >= maxSteps);
  if (msg) msg.textContent = T(boardFull ? 'fwdFull' : 'fwdCap').replace('{n}', String(G.fwd.line.length));

  if (wantVcx) {
    if (!RV_MODE && !G.review && !G.ana.busy && G.moves.length > 0) anaCalc();
    vcxPopShow(T(wantA === 'VCF' ? 'fwdVcfNone' : 'fwdVctNone')
      .replace('{c}', T(atkFix === 1 ? 'fwdBlack' : 'fwdWhite')));
  }
  renderFwdSeq(); paint();
}

function fwdShowIdx() {
  if (G.fwd.hover >= 0) return G.fwd.hover;
  if (G.fwd.idx >= 0) return G.fwd.idx;
  if (G.fwd.committed >= 0) return G.fwd.committed;
  return G.fwd.line.length - 1;
}

var FWD_HOLD_MS = 140;
var fwdPaintPend = false;
function fwdPaintSoon() {
  if (fwdPaintPend) return;
  fwdPaintPend = true;
  (window.requestAnimationFrame || function (f) { setTimeout(f, 16); })(function () {
    fwdPaintPend = false; paint();
  });
}
function fwdHover(i) {
  if (G.fwd.hoverTimer) { clearTimeout(G.fwd.hoverTimer); G.fwd.hoverTimer = 0; }
  if (G.fwd.hover === i) return;
  G.fwd.hover = i;
  fwdPaintSoon();
}
function fwdHoverRelease() {
  if (G.fwd.hoverTimer) clearTimeout(G.fwd.hoverTimer);
  G.fwd.hoverTimer = setTimeout(function () {
    G.fwd.hoverTimer = 0;
    if (G.fwd.hover >= 0) { G.fwd.hover = -1; fwdPaintSoon(); }
  }, FWD_HOLD_MS);
}
function fwdHoverCancel() {
  if (G.fwd.hoverTimer) { clearTimeout(G.fwd.hoverTimer); G.fwd.hoverTimer = 0; }
  G.fwd.hover = -1;
}

function fwdOkUI() {
  if (!els.btn_fwd_ok) return;
  els.btn_fwd_ok.classList.toggle('on', G.fwd.sel >= 0 && G.fwd.sel < (G.fwd.line || []).length);
}

function renderFwdSeq() {
  var seq = els.fwdSeq;
  if (!seq) return;
  var line = G.fwd.line || [];
  seq.innerHTML = '';
  var show = fwdShowIdx();
  line.forEach(function (m, i) {
    var s = document.createElement('button');
    s.type = 'button';
    s.className = 'fwc ' + (m.c === 1 ? 'b' : 'w')
      + (i === show ? ' cur' : '')
      + (i === G.fwd.sel ? ' sel' : '')
      + (G.fwd.committed >= 0 && i > G.fwd.committed ? ' dim' : '');
    s.textContent = coordName(m.x, m.y);
    s.title = (m.c === 1 ? T('fwdBlack') : T('fwdWhite')) + ' · ' + (i + 1);
    s.onmouseenter = function () { fwdHover(i); };
    s.onmouseleave = function () { fwdHoverRelease(); };
    s.onclick = function () { fwdSelect(i); };
    seq.appendChild(s);
  });
  if (!line.length && !G.fwd.busy && els.fwdMsg) els.fwdMsg.textContent = T('fwdIdle');
}

function fwdSelect(i) {
  if (!G.fwd.on || !G.fwd.line.length) return;
  if (i < 0 || i >= G.fwd.line.length) return;
  if (G.fwd.committed >= 0 && i <= G.fwd.committed) {

    G.fwd.sel = -1; G.fwd.idx = i; fwdOkUI(); renderFwdSeq(); paint(); return;
  }
  G.fwd.sel = i; G.fwd.idx = i;
  fwdOkUI(); renderFwdSeq(); paint();
}
function fwdStep(d) {
  if (!G.fwd.on || !G.fwd.line.length) return;
  var len = G.fwd.line.length;
  var cur = (G.fwd.idx >= 0) ? G.fwd.idx : len - 1;
  G.fwd.idx = Math.max(-1, Math.min(len - 1, cur + d));
  fwdHoverCancel();
  renderFwdSeq(); paint();
}

function fwdCommit() {
  var i = G.fwd.sel;
  if (i < 0 || i >= (G.fwd.line || []).length) return;
  var line = G.fwd.line.slice(0, i + 1);
  var from = G.fwd.committed + 1;
  G.fwd.committed = i; G.fwd.sel = -1; G.fwd.idx = i;
  G.fwd.hold = true;
  fwdHoverCancel();
  fwdOkUI(); renderFwdSeq();
  for (var k = from; k < line.length; k++) {
    if (!place(line[k].x, line[k].y)) break;
  }
  if (!G.fwd.on) { paint(); return; }
  afterMove();
  paint();

}

function anaStop() {
  G.ana.gen++;
  anaLiveStop();
  if (G.ana.defTimer) { clearTimeout(G.ana.defTimer); G.ana.defTimer = null; }
  G.ana.defWinUntil = 0; G.ana.defRefining = false;
  G.ana.busy = false; G.ana.kind = '';

  if (G.ana.deferTmr) { clearTimeout(G.ana.deferTmr); G.ana.deferTmr = null; }
  anaMark(null);
  renderAna(T('anStopped'));
  paint();
}

async function anaNbest() {
  if (!anaGuard(0)) return;
  aiStandDown();
  var N = anaIp();
  ++G.ana.gen;
  G.ana.busy = true; G.ana.kind = 'nbest';
  G.ana.marks = []; G.ana.rows = [];
  setPvLine([]);
  anaMark(null);
  renderAna(T('anNbestRun').replace('{d}', '0'));
  anaLiveRun('nbest', N, 'tagNbest');
}

var BAL_OPEN_TJ = [
  [[7, 7], [8, 8], [9, 9]],
  [[7, 7], [8, 8], [9, 8]],
  [[7, 7], [8, 8], [9, 7]],
  [[7, 7], [8, 8], [9, 6]],
  [[7, 7], [8, 8], [9, 5]],
  [[7, 7], [8, 8], [8, 7]],
  [[7, 7], [8, 8], [8, 6]],
  [[7, 7], [8, 8], [8, 5]],
  [[7, 7], [8, 8], [7, 6]],
  [[7, 7], [8, 8], [7, 5]],
  [[7, 7], [8, 8], [6, 6]],
  [[7, 7], [8, 8], [6, 5]],
  [[7, 7], [8, 8], [5, 5]],
  [[7, 7], [7, 8], [7, 9]],
  [[7, 7], [7, 8], [9, 9]],
  [[7, 7], [7, 8], [8, 8]],
  [[7, 7], [7, 8], [9, 8]],
  [[7, 7], [7, 8], [9, 7]],
  [[7, 7], [7, 8], [7, 6]],
  [[7, 7], [7, 8], [9, 6]],
  [[7, 7], [7, 8], [7, 5]],
  [[7, 7], [7, 8], [8, 5]],
  [[7, 7], [7, 8], [8, 9]],
  [[7, 7], [7, 8], [8, 7]],
  [[7, 7], [7, 8], [8, 6]],
  [[7, 7], [7, 8], [9, 5]],
];
function balClosestToZero(cands, nearC, nearR) {
  if (!cands || !cands.length) return null;
  var scope = cands;
  if (nearR > 0 && nearC >= 0) {
    var near = cands.filter(function (c) {
      return Math.max(Math.abs(c.x - nearC), Math.abs(c.y - nearC)) <= nearR;
    });
    if (near.length) scope = near;
  }
  var best = null, bv = Infinity;
  scope.forEach(function (c) {
    var v = evalNum(c.eval);
    if (!isNaN(v) && Math.abs(v) < bv) { bv = Math.abs(v); best = c; }
  });
  return best || scope[0];
}

function balLegalAt(board, x, y, side) {
  if (!board[y] || board[y][x]) return false;
  if (side === 1 && renjuRule() && vcxForbidden(board, x, y)) return false;
  return true;
}

var _balCidSeq = 0;
async function balBalancedPick(board, side, rule, turnMs, gen, lane) {
  var qMs = Math.max(600, Math.min(1500, Math.round((turnMs || 2000) * 0.6)));
  var cid = 'calc-openbal-' + side + '-' + (++_balCidSeq);
  var scanNative = async function (n) {
    var j = await apiBalance({
      board: board, moveList: [], n: n, mode: 'two', rule: rule,
      turnMs: qMs, lane: lane || 'sub', cid: cid, side: side,
    }, n * qMs + 25000);
    if (gen !== G.ana.gen) return null;
    if (!j || j.swap) return null;
    return j.moves || [];
  };
  var rounds = [1, 2];
  for (var ri = 0; ri < rounds.length; ri++) {
    var mv = null;
    try { mv = await scanNative(rounds[ri]); } catch (e) { mv = null; }
    if (gen !== G.ana.gen) return null;
    if (mv && mv.length) {
      for (var k = 0; k < mv.length; k++) {
        if (balLegalAt(board, mv[k][0], mv[k][1], side)) return { x: mv[k][0], y: mv[k][1] };
      }
    }
  }
  if (gen !== G.ana.gen) return null;
  return null;
}

async function openBalChain(rule, turnMs, gen) {
  var c = (N - 1) >> 1;
  var board = G.board.map(function (r) { return r.slice(); });
  var out = [], stones = 0;
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) if (board[y][x]) stones++;
  if (!stones) { board[c][c] = 1; stones = 1; out.push({ x: c, y: c, color: 'b', seq: '1' }); }
  if (out.length !== 1) return out;
  var qMs = Math.max(600, Math.min(2000, Math.round((turnMs || 2000) * 0.8)));
  G.ana.balEval = null; G.ana.balMode = null;
  var j2 = null;
  try {
    j2 = await apiBalance({
      board: board, moveList: [], n: 1, mode: 'two', rule: rule,
      turnMs: qMs, lane: 'main', cid: 'calc-openbal2-' + (++_balCidSeq),
      side: 2,
    }, qMs + 25000);
  } catch (e2) { j2 = null; }
  if (gen !== G.ana.gen) return out;
  var pair = (j2 && !j2.swap && j2.moves) ? j2.moves.slice(0, 2) : [];
  if (pair.length === 2 && balLegalAt(board, pair[0][0], pair[0][1], 2)) {
    board[pair[0][1]][pair[0][0]] = 2;
    if (balLegalAt(board, pair[1][0], pair[1][1], 1)) {
      out.push({ x: pair[0][0], y: pair[0][1], color: 'w', seq: '2' });
      out.push({ x: pair[1][0], y: pair[1][1], color: 'b', seq: '3' });
      G.ana.balEval = (j2 && j2.eval != null) ? j2.eval : null;
      G.ana.balMode = 'two';
      return out;
    }
    board[pair[0][1]][pair[0][0]] = 0;
  }
  var sides = [2, 1], lanes = ['sub', 'sub'];
  for (var i = 0; i < sides.length && out.length < 3; i++) {
    var p = null;
    try { p = await balBalancedPick(board, sides[i], rule, turnMs, gen, lanes[i]); }
    catch (e) { p = null; }
    if (gen !== G.ana.gen) return out;
    if (!p) break;
    board[p.y][p.x] = sides[i];
    out.push({ x: p.x, y: p.y, color: (sides[i] === 1) ? 'b' : 'w', seq: String(out.length + 1) });
  }
  G.ana.balMode = 'one';
  return out;
}

function balDoneMsg(n, names, ev) {
  var base = T('anBalDone').replace('{n}', String(n)).replace('{list}', names.join(', '));
  if (ev == null || isNaN(+ev)) return base;
  return base + T('anBalEval').replace('{v}', String(Math.abs(Math.round(+ev))));
}

function balOpenHintTxt() {
  if (G.moves.length > 3) return '';
  var pool = T('anBalOpenHints');
  if (!pool || !pool.length || typeof pool === 'string') return '';
  var left = pool.slice();
  var n = Math.min(left.length, 1 + Math.floor(Math.random() * 2));
  var out = [];
  for (var i = 0; i < n && left.length; i++) {
    out.push(left.splice(Math.floor(Math.random() * left.length), 1)[0]);
  }
  return '\n　※ ' + out.join('\n　※ ');
}

// ---- balance points: one uninterrupted balance search, picks live on the board ----------------
// Rapfi's YXBALANCETWO is a search, not a "compute N times" API: with a long INFO TIMEOUT_TURN it
// simply keeps deepening and streams INFO PV blocks while it runs. So the page starts ONE search
// (op=balance with live=1, so the host does not cap the budget) and rebuilds the marks from every
// tick - the picks drift exactly like the official bundle, and nothing ever restarts. Pressing the
// key a second time stops the search and keeps the last picks as static marks; the user plays them
// personally, each mark clears when a stone of its own colour lands on it (undo restores it).
var BAL = { on: false, job: null, acc: [], cur: [], need: 2, depth: 0, t0: 0,
            logT: 0, logD: -1, fails: 0, stageT: 0, lastPaint: 0, watch: 0,
            lastEv: null, lastWr: null, lastEvRaw: '', curLine: null };

/* 2026-11-05 (user): point count is no longer a separate big button / drop-down but the right half of the same segmented control as Balance: clicking cycles 1 point -> 2 points -> 1 point, the label shows the current value (1 pt / 2 pt), disabled while the balance search runs. Convention matches the old version: an empty board still gets the official 3-move balance opening, regardless of the point count. */
var BAL_POINT_N = (function () {
  try { var v = parseInt(localStorage.getItem('gb_bal_point_n') || '2', 10); return (v === 1) ? 1 : 2; }
  catch (e) { return 2; }
})();
function balPN() { return BAL_POINT_N; }
function balPNLabel() {
  if (!els.btn_an_baln) return;
  els.btn_an_baln.textContent = T('balPtBtn').replace('{n}', String(BAL_POINT_N));
  els.btn_an_baln.title = T('balPtHint');
  els.btn_an_baln.classList.toggle('on', !!(BAL && BAL.on));
}
function balPNSet(n) {
  BAL_POINT_N = (n === 1) ? 1 : 2;
  try { localStorage.setItem('gb_bal_point_n', String(BAL_POINT_N)); } catch (e) {}
  balPNLabel();
}
function balUI() {
  if (!els.btn_an_bal) return;
  var on = !!(typeof BAL !== 'undefined' && BAL && BAL.on);
  els.btn_an_bal.classList.toggle('on', on);
  els.btn_an_bal.textContent = on ? T('balStopShow') : T('anBalBtn');
  els.btn_an_bal.title = on ? T('balRunTip') : T('balTip');
  if (els.btn_an_baln) els.btn_an_baln.disabled = on;
  balPNLabel();
}

// A balance mark disappears only when a stone of the colour printed on it sits on that point.
// Visibility is re-derived from the board every paint, so undoing that stone brings the mark back;
// the other mark is untouched, and all of them are gone only once every colour matches.
function balMarkMatched(m) {
  if (!m || m.x == null || m.y == null) return true;
  var row = G.board[m.y];
  var v = row ? (row[m.x] | 0) : 0;
  if (!v) return false;
  var want = (m.color === 'w') ? 2 : (m.color === 'b' ? 1 : 0);
  return want ? v === want : true;   // legacy mark without colour: any stone counts
}
function balMarksLeft() {
  var n = 0;
  for (var i = 0; i < G.ana.marks.length; i++)
    if (!balMarkMatched(G.ana.marks[i])) n++;
  return n;
}

function balAbort() {
  if (typeof BAL === 'undefined' || !BAL || !BAL.on) return;
  BAL.on = false; BAL.acc = []; BAL.cur = []; BAL.curLine = null;
  balLiveStop();
  if (els.btn_an_baln) els.btn_an_baln.disabled = false;
  balUI();
}

// A real move (human or AI) invalidates the picks - stop quietly instead of leaving a dead job.
function balBoardChanged() {
  if (typeof BAL === 'undefined' || !BAL || !BAL.on) return;
  balAbort();
}

// One log line per visible improvement (or every 6 s): the engine log has 60 lines of history, and
// a live search ticks several times a second.
function balLogStat() {
  var now = Date.now();
  if (now - BAL.logT < 6000 && (BAL.depth || 0) <= BAL.logD) return;
  BAL.logT = now; BAL.logD = BAL.depth || 0;
  renderAna(T('balRunStat')
    .replace('{d}', String(BAL.depth || 0))
    .replace('{t}', String(Math.max(0, Math.round((now - BAL.t0) / 1000)))));
}

function balLiveStop() {
  if (BAL.watch) { clearTimeout(BAL.watch); BAL.watch = 0; }
  if (BAL.job) { try { BAL.job.stop(); } catch (e) {} BAL.job = null; }
}

function balLiveRun(body, onTick, onEnd) {
  return LocalAI.balanceLive(body, onTick, onEnd);
}

// The board the current stage searches: the real position plus the points already committed.
function balStageBoard() {
  var b = G.board.map(function (r) { return r.slice(); });
  for (var i = 0; i < BAL.acc.length; i++) {
    var m = BAL.acc[i];
    if (m && m.x != null) b[m.y][m.x] = (m.color === 'b') ? 1 : 2;
  }
  return b;
}

// BALANCE_TWO answers with a pair: the root move plus its balanced reply, which are the first two
// coordinates of the streamed BESTLINE.
function balPairOf(res) {
  var c = (res && res.candidates) ? res.candidates[0] : null;
  if (!c || !c.line || c.line.length < 2) return null;
  var a = c.line[0], b = c.line[1];
  if (!a || !b) return null;
  var bd = balStageBoard();
  if (!bd[a[1]] || !bd[b[1]]) return null;
  if (bd[a[1]][a[0]] || bd[b[1]][b[0]]) return null;
  return [a, b];
}

function balMarksAll() {
  var out = BAL.acc.slice();
  var base = G.moves.length + out.length;
  for (var i = 0; i < BAL.cur.length; i++) {
    var p = BAL.cur[i];
    out.push({ x: p[0], y: p[1], seq: String(out.length + 1),
               color: ((base + i) % 2 === 0) ? 'b' : 'w' });
  }
  // Never show more points than the user asked for (the pair can overshoot by one).
  return out.slice(0, Math.max(1, BAL.need || out.length));
}

function balCommitCur() {
  if (!BAL.cur.length) return;
  BAL.acc = balMarksAll();
  BAL.cur = [];
}

function balOnTick(res, gen, bv) {
  if (!BAL.on || gen !== G.ana.gen) return;
  if (BAL.watch) { clearTimeout(BAL.watch); BAL.watch = 0; }
  if (G.moves.length !== bv) { balLiveStop(); return; }
  var d = (res && res.depth) || 0;
  if (d > BAL.depth) { BAL.depth = d; BAL.stageT = Date.now(); }
  /* A balance pick's score is the 'evaluation after playing this one / these two moves' (closer to 0 = more balanced, see gomocalc), so the whole group of marks shares one live score; the ring shows it plus the win rate converted from it. */
  var c0b = (res && res.candidates && res.candidates[0]) || null;
  if (c0b) {
    /* 2026-11-05 (user): mapRes normalises eval to a **string** ('+18' / '-M3'); the old code only accepted typeof === 'number', so it never assigned and the ring showed only 50%. Now numbers are parsed by evalNum (same convention as routes / dashboard) and the raw text is kept for the M mate format. */
    if (typeof c0b.eval === 'string' && c0b.eval) BAL.lastEvRaw = c0b.eval;
    var evn = evalNum(c0b.eval);
    if (!isNaN(evn)) BAL.lastEv = evn;
    // Only overwrite when the engine actually gave WINRATE; mapRes's 0.5 fallback is not a real win rate
    if (c0b.wrKnown && typeof c0b.winrate === 'number') BAL.lastWr = c0b.winrate;
  }
  /* Routes use the engine's full BESTLINE (first move + opponent's balance reply + subsequent PV); balance routes and board marks share a source, see balSetMarks -> rtSetBal. */
  if (c0b && c0b.line && c0b.line.length)
    BAL.curLine = c0b.line.map(function (q) { return [q[0] | 0, q[1] | 0]; });
  var pr = balPairOf(res);
  var now = Date.now();
  if (pr) {
    BAL.cur = pr;
    if (now - BAL.lastPaint >= 150) {
      BAL.lastPaint = now;
      balSetMarks(balMarksAll());
      paint();
    }
  }
  balLogStat();
  balMaybeAdvance(gen);
}

// More points than one pair: once the current stage has stopped improving for a few seconds, take
// its pair, extend the board and let the same live search continue on the new position. Invisible
// to the user (no round counter), and never triggered for the default 2-point setting.
function balMaybeAdvance(gen) {
  if (BAL.acc.length + 2 >= BAL.need) return;
  if (!BAL.cur.length) return;
  if (Date.now() - BAL.stageT < 4000) return;
  balCommitCur();
  balSetMarks(balMarksAll());
  paint();
  balLiveStop();
  balLiveStart(gen);
}

function balLiveStart(gen) {
  var bv = G.moves.length;                 // the real game must not move under us
  var mvN = bv + BAL.acc.length;
  var side = (mvN % 2 === 0) ? 1 : 2;
  BAL.cur = [];
  BAL.stageT = Date.now();
  BAL.job = balLiveRun({
    board: balStageBoard(), moveList: [], n: 1, mode: 'two', rule: engineRule(),
    live: 1, side: side, lane: 'main', cid: 'calc-bal-live-' + mvN + '-' + BAL.acc.length,
  }, function (res) { balOnTick(res, gen, bv); }, function (ev) { balOnEnd(ev, gen); });
  // Safety net: if the engine does not stream anything within a couple of seconds, this build's
  // answer path is one-shot - fall back to plain pair requests instead of sitting there silently.
  if (BAL.watch) clearTimeout(BAL.watch);
  BAL.watch = setTimeout(function () {
    BAL.watch = 0;
    if (!BAL.on || gen !== G.ana.gen) return;
    if (BAL.depth || BAL.cur.length) return;
    balLiveStop();
    BAL.fails = 99;
    balFallback(gen);
  }, 2500);
}

// Fell back to one-shot pair requests (engine did not stream): same picks, no live drift.
async function balFallback(gen) {
  var need = BAL.need;
  var bm = balStageBoard();
  var ply = G.moves.length + BAL.acc.length;
  var out = BAL.acc.slice();
  var depth = BAL.depth;
  while (out.length < need && BAL.on && gen === G.ana.gen) {
    var cur = out.length;
    var j = null;
    try {
      j = await apiBalance({
        board: bm, moveList: [], n: 1, mode: 'two', rule: engineRule(),
        turnMs: 1200, lane: 'main', cid: 'calc-bal-fb-' + ply + '-' + cur,
        side: ((ply + cur) % 2 === 0) ? 1 : 2,
      }, 30000);
    } catch (e) { j = null; }
    if (!BAL.on || gen !== G.ana.gen) return;
    if (!j || !j.moves || !j.moves.length) break;
    depth = Math.max(depth, j.depth || 0);
    var added = 0;
    for (var k = 0; k < j.moves.length && out.length < need; k++) {
      var p = j.moves[k];
      if (!p || bm[p[1]][p[0]]) continue;
      var sideK = ((ply + out.length) % 2 === 0) ? 1 : 2;
      bm[p[1]][p[0]] = sideK;
      out.push({ x: p[0], y: p[1], seq: String(out.length + 1), color: sideK === 1 ? 'b' : 'w' });
      added++;
    }
    if (!added) break;
  }
  if (!BAL.on || gen !== G.ana.gen) return;
  BAL.acc = out;
  BAL.depth = depth;
  balSetMarks(balMarksAll());
  paint();
  balLogStat();
  if (!out.length) { balFinish(); renderAna(T('anBalNoEngine')); paint(); }
}

function balOnEnd(ev, gen) {
  BAL.job = null;
  if (!BAL.on || gen !== G.ana.gen) return;
  // Superseded by a move / the AI, or the engine dropped the search: retry, then report.
  if (++BAL.fails <= 2) {
    setTimeout(function () { if (BAL.on && gen === G.ana.gen && !BAL.job) balLiveStart(gen); }, 400);
    return;
  }
  balFinish();
  renderAna(T('anBalNoEngine'));
  paint();
}

function balFinish() {
  BAL.on = false;
  balUI();
  if (els.btn_an_baln) els.btn_an_baln.disabled = false;
  balPNLabel();
  /* Marks / routes stay; the stop path re-attaches them as static marks (kind 'bal'). */
  G.ana.busy = false; G.ana.kind = '';
  anaMark(null);
}

// Empty board: the balanced opening comes from the official opening chain, not from a deep search,
// so it is a single quick pass.
async function balOpenStart(gen) {
  var marksE = [];
  try { marksE = await openBalChain(engineRule(), Math.max(2000, S.turnMs || 2000), gen); } catch (e) { marksE = []; }
  if (!BAL.on || gen !== G.ana.gen) return;
  if (marksE.length < 3) {
    var cyB = (N - 1) >> 1;
    marksE = [{ x: cyB, y: cyB, color: 'b', seq: '1' }];
    var fbk = BAL_OPEN_TJ[Math.floor(Math.random() * BAL_OPEN_TJ.length)];
    marksE.push({ x: fbk[1][0], y: fbk[1][1], color: 'w', seq: '2' });
    marksE.push({ x: fbk[2][0], y: fbk[2][1], color: 'b', seq: '3' });
  }
  BAL.acc = marksE.slice(0, BAL.need);
  balSetMarks(BAL.acc);
  paint();
  renderAna(T('balOpenDone'));
}

function balToggle() {
  if (BAL.on) {
    var picks;
    G.ana.gen++;                       // drop whatever tick is in flight
    BAL.on = false;
    balLiveStop();                     // STOP to the engine; late INFO blocks are already dead by gen
    balCommitCur();
    picks = BAL.acc.slice(0, BAL.need);
    balFinish();
    if (!picks.length) {
      renderAna(T('anBalNoEngine'));
      paint();
      return;
    }
    /* 2026-11-11 (user): clicking again = stop only, **do not auto-place**. Marks stay for Black and White separately; when the user plays to a marked spot that mark disappears immediately while the other stays, all matched clears both; undo restores the corresponding mark (visibility computed live from the board, no subtraction counters). */
    balSetMarks(picks);
    G.ana.kind = 'bal';                // static marks stay alive across ordinary moves
    paint();
    renderAna(balDoneMsg(picks.length, picks.map(function (m) { return coordName(m.x, m.y); }), null) +
      T('anBalColor') + T('balKept'));
    return;
  }
  if (!anaGuard(0)) return;
  anaSolo('bal');
  aiStandDown();
  BAL.on = true; BAL.acc = []; BAL.cur = []; BAL.depth = 0; BAL.curLine = null;
  BAL.lastEv = null; BAL.lastWr = null; BAL.lastEvRaw = '';
  BAL.t0 = Date.now(); BAL.logT = 0; BAL.logD = -1; BAL.fails = 0; BAL.lastPaint = 0;
  // 2026-11-04 (user): Balance gives only 1 point / 2 points (empty board still gets the official opening's 3 moves)
  BAL.need = !G.moves.length ? 3 : Math.max(1, Math.min(2, balPN()));
  var gen = ++G.ana.gen;
  if (els.btn_an_baln) els.btn_an_baln.disabled = true;
  G.ana.busy = true; G.ana.kind = 'bal';
  G.ana.marks = []; G.ana.rows = [];
  setPvLine([]);
  anaMark(els.btn_an_bal);
  balUI();
  renderAna(T('balStart'));
  paint();
  if (!G.moves.length) balOpenStart(gen); else balLiveStart(gen);
}

function balSetMarks(arr) {
  var WHITE_DISC = 'rgba(70,190,255,.95)';
  G.ana.balBase = G.moves.length;   // these marks belong to THIS board state
  /* Each balance pick is a ring: index on top, win rate in the upper half and the engine score in the lower half - the same reading order as the web calculator. 2026-11-05 (user): the paired points each show **their own pair's** values (web applyBalance convention): even point = current mover's viewpoint, odd point = opponent's (win rate 1-wr, score negated); scores keep the engine's raw text and mates keep M format (+M3 / -M3). */
  var raw = (typeof BAL.lastEvRaw === 'string' && BAL.lastEvRaw) ? BAL.lastEvRaw : '';
  var baseEv = (typeof BAL.lastEv === 'number') ? BAL.lastEv : null;
  var baseWr = (typeof BAL.lastWr === 'number') ? BAL.lastWr : null;
  var line0 = (BAL && BAL.curLine && BAL.curLine.length > 1)
    ? BAL.curLine.map(function (q) { return [q[0] | 0, q[1] | 0]; }) : null;
  var vals = arr.map(function (m, i) {
    var flip = (i % 2 === 1);
    var evOwn = (typeof m.ev === 'number') ? m.ev : null;
    var ev = evOwn != null ? (flip ? -evOwn : evOwn) : baseEv;
    var sc = '';
    if (typeof m.evRaw === 'string' && m.evRaw) sc = flip ? flipEvalText(m.evRaw) : fmtEval(m.evRaw);
    else if (raw) sc = flip ? flipEvalText(raw) : fmtEval(raw);
    else if (ev != null) sc = fmtEval(ev);
    var wrv = (typeof m.wr === 'number') ? m.wr : baseWr;
    var wrNum = (wrv != null) ? (flip ? 1 - wrv : wrv)
                             : (ev == null ? null : 1 / (1 + Math.exp(-ev / 200)));
    return { sc: sc, wrNum: wrNum };
  });
  G.ana.marks = arr.map(function (m, i) {
    return { x: m.x, y: m.y, badge: m.seq, label: (vals[i].wrNum == null) ? ''
             : (Math.round(vals[i].wrNum * 100) + '%'), sub: vals[i].sc, tier: -1, inline: true,
             color: (m.color === 'w') ? 'w' : 'b',
             col: m.color === 'b' ? null : WHITE_DISC };
  });
  G.ana.rows = arr.map(function (m, i) {
    return { i: i, badge: m.seq, coord: coordName(m.x, m.y), eval: '', pv: '', tier: -1,
             col: m.color === 'b' ? null : WHITE_DISC };
  });
  /* 2026-11-05 (user): balance points also lay related routes - mapped 1:1 to the marks above (2 points -> 2 routes, 1 point -> 1). The first point carries the whole line returned by the paired search (first move + opponent's balance reply), the rest carry only their own coordinate; score / win rate use the same convention as the marks (viewpoint of that row's first move), so numbers on both sides match point by point. */
  var rrows = arr.map(function (m, i) {
    var line = (i === 0 && line0) ? line0.slice() : [[m.x, m.y]];
    return {
      coord: [m.x, m.y], depth: BAL.depth || 0,
      wr: vals[i].wrNum, ev: vals[i].sc || '–', line: line,
      side: (m.color === 'b') ? 1 : 2,
    };
  });
  rtSetBal(rrows);
  if (linkSessionOn() && arr.length) {
    var gm2 = null;
    try { var bb = els.board.getBoundingClientRect(); gm2 = { gap: Math.round(bb.width / 14) }; } catch (e) { gm2 = { gap: 40 }; }
    var cellsP = arr.map(function (m) { return m.x + ',' + m.y + ',' + m.seq + ',' + m.color + ',' + (m.ev || ''); });
    tellHost({ type: 'balance', on: true, gap: gm2.gap, cells: cellsP.join(';') });
  }
}

function wireAnalysis() {
  wireCurveHover();
  if (!els.btn_an_calc) return;

  els.btn_an_calc.onclick = function () { liveAnaToggle(); };

  els.btn_fwd.onclick = function () { fwdToggle(); };

  if (els.btn_fwd_vcf) els.btn_fwd_vcf.onclick = function () { fwdFind('VCF'); };
  if (els.btn_fwd_vct) els.btn_fwd_vct.onclick = function () { fwdFind('VCT'); };
  els.btn_fwd_ok.onclick = function () { fwdCommit(); };
  els.btn_fwd_prev.onclick = function () { fwdStep(-1); };
  els.btn_fwd_next.onclick = function () { fwdStep(1); };

  if (els.btn_fwd_clear) els.btn_fwd_clear.onclick = function () { clearAllMarks(); };
  if (els.vcxPop_close) els.vcxPop_close.onclick = function () { if (els.vcxPop) els.vcxPop.hidden = true; };

  window.addEventListener('keydown', function (e) {
    if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return;
    if (!G.fwd || !G.fwd.on || !G.fwd.line.length) return;
    if (RV_MODE || G.review) return;
    var t = e.target;
    if (t && t.tagName && /^(INPUT|SELECT|TEXTAREA)$/.test(t.tagName)) return;
    fwdStep(e.key === 'ArrowLeft' ? -1 : 1);
    e.preventDefault();
  });
  els.btn_an_defend.onclick = function () {
    if (G.ana.busy && G.ana.kind === 'defend') { anaDefendStop(); return; }
    aiStandDown(); anaDefend(true);
  };
  els.btn_an_bal.onclick = function () { balToggle(); };

  balUI();
  balPNLabel();
  /* Point-count right half: clicking cycles 1 pt -> 2 pts -> 1 pt (no separate big button); disabled during search by balUI */
  if (els.btn_an_baln) els.btn_an_baln.onclick = function () {
    if (BAL && BAL.on) return;
    var n = (BAL_POINT_N === 1) ? 2 : 1;
    balPNSet(n);
    toast(T('anBalnSet').replace('{n}', String(n)));
  };
  els.num_nbest.onchange = function () {
    S.nbest = Math.max(1, Math.min(8, Math.round(+els.num_nbest.value || 3)));
    els.num_nbest.value = String(S.nbest);
    if (els.sel_multiPv) els.sel_multiPv.value = String(S.nbest);
    save();
  };
  els.num_nbest.value = String(anaIp());
  renderAna(T('anIdle'), true);
  rtRender();
}

function gbOf(mb) { mb = mb | 0; return mb >= 1024 ? (mb / 1024).toFixed(1) + ' GB' : mb + ' MB'; }

function kbStr(kb) {
  kb = kb | 0;
  if (kb <= 0) return '—';
  return kb >= 1024 ? (kb / 1024).toFixed(0) + 'MB' : kb + 'KB';
}

function sysInfoCards() {
  var s = G.sysInfo;
  if (!s) return null;
  var ca = s.cache || {};
  var isa = s.isa || {};

  var cpuSub = T('abSysCores').replace('{p}', s.physCores | 0).replace('{l}', s.logiCores | 0);
  if (s.mhz) cpuSub += ' · ' + (s.mhz / 1000).toFixed(2) + 'GHz';
  if (ca.l1 || ca.l2 || ca.l3) {
    cpuSub += ' · ' + T('abSysCache')
      .replace('{a}', kbStr(ca.l1)).replace('{b}', kbStr(ca.l2)).replace('{c}', kbStr(ca.l3));
  }

  var isaMain = ['AVX2 ' + (isa.avx2 ? '✓' : '✗'),
                 'AVX-512 ' + (isa.avx512 ? '✓' : '✗'),
                 'VNNI ' + ((isa.avxvnni || isa.avx512vnni) ? '✓' : '✗')].join(' · ');
  var isaSub = T('abSysEngine') + ' ' +
    (s.native ? (s.variant || T('sysNative')) + '（' + T('sysNative') +
                (s.variantBench && s.variantBench === s.variant ? ' · ' + T('sysBench') : '') + '）'
              : T('sysWasm'));

  var memSub = T('abSysUsed').replace('{u}', s.memLoad | 0).replace('{a}', gbOf(s.memAvailMB));

  var osLine = (s.osName || '') + (s.osBuild ? ' (build ' + s.osBuild + ')' : '');
  if (s.diskFreeGB) osLine += ' · ' + T('sysDisk') + ' ' + s.diskFreeGB + 'GB';
  return {
    cpu: s.cpuName || T('sysUnknown'), cpuSub: cpuSub,
    isa: isaMain, isaSub: isaSub,
    mem: gbOf(s.memTotalMB), memSub: memSub,
    os: osLine || T('sysUnknown'),
  };
}

function sysCardsHtml() {
  var c = sysInfoCards();
  if (!c) return '';
  function card(title, main, sub) {
    return '<div class="ab-sys-c"><div class="ab-sys-t">' + escHtml(title) +
           '</div><div class="ab-sys-v">' + escHtml(main) +
           '</div><div class="ab-sys-s">' + escHtml(sub) + '</div></div>';
  }
  return '<div class="ab-sys">' +
           card(T('abSysCpu'), c.cpu, c.cpuSub) +
           card(T('abSysIsa'), c.isa, c.isaSub) +
           card(T('abSysMem'), c.mem, c.memSub) +
         '</div>' +
         '<div class="ab-lic">' + escHtml(c.os) + '</div>';
}

function renderSysInfo() {
  var el = els.sysInfo;
  if (!el) return;
  el.innerHTML = sysCardsHtml();
}

function renderAboutSys() {
  var cards = sysCardsHtml();
  if (!cards) return '<div class="ab-h2">' + escHtml(T('abSys')) + '</div>' +
                 '<div class="ab-lic">' + escHtml(T('abSysNone')) + '</div>';
  return '<div class="ab-h2">' + escHtml(T('abSys')) + '</div>' + cards;
}

var HASH_FLOOR_MB = 64;

function renderHashInfo() {
  var el = els.hashInfo;
  if (!el) return;
  var fullMB = (G.hashEffMB || S.hashMB) | 0;
  var h = '<div class="si-r"><span class="si-k">' + escHtml(T('hmExcl')) +
          '</span><span class="si-v">' + escHtml(T('hmExclVal').replace('{m}', fullMB)) +
          '</span></div>';
  h += '<div class="si-r"><span class="si-k">' + escHtml(T('hmFloor')) +
       '</span><span class="si-v">' + escHtml(T('hmFloorVal').replace('{m}', HASH_FLOOR_MB)) +
       '</span></div>';
  var si = G.sysInfo || {};
  var tot = si.memTotalMB | 0, av = si.memAvailMB | 0;

  var sumMB = fullMB + HASH_FLOOR_MB * 2;
  var line = T('hmSum') + ' ' + sumMB + 'MB';

  if (tot > 0) line += ' · ' + T('sysMem') + ' ' + (tot >= 1024 ? (tot / 1024).toFixed(1) + 'GB' : tot + 'MB') +
                       ' · ' + T('sysAvail') + ' ' + (av >= 1024 ? (av / 1024).toFixed(1) + 'GB' : av + 'MB') +
                       ' · ' + T('hmPct') + ' ' + (sumMB / tot * 100).toFixed(1) + '%';
  h += '<div class="si-r"><span class="si-k">' + escHtml(T('hmUse')) +
       '</span><span class="si-v">' + escHtml(line) + '</span></div>';
  el.innerHTML = h;
}

function buildSelects() {
  var host = G.host || {};
  // Threads/hash: the host-persisted value is the single source of truth. Page localStorage is
  // unreliable - Chromium commits DOMStorage lazily (~5s) while the app terminates the WebView2
  // child on exit, so an uncommitted write is lost (observed: set 5 -> restart read back 3).
  // The host writes it synchronously on engineConfig (host.cpp SaveEnginePrefs) and sends it
  // back with the handshake; prefer it here, and keep the local dedicated key as a fallback.
  var _e = enginePrefGet();
  if (_e.cores >= MIN_THREADS) S.cores = _e.cores;
  if (_e.hashMB >= 1) S.hashMB = _e.hashMB;
  if (host.userThreads >= MIN_THREADS) S.cores = host.userThreads;
  if (host.userHashMB >= 1) S.hashMB = host.userHashMB;
  if (host.userThreads >= MIN_THREADS || host.userHashMB >= 1) enginePrefSet(S.cores, S.hashMB);
  if (!(host.threadsMax >= 1)) return;
  renderSysInfo();
  var maxT = Math.max(1, host.threadsMax || 1);
  //     t=10 2879K nps / d22  ·  t=12 3567K / d29  ·  t=14~16 4.0M+ / d30
  // 10 s: T4 depth 23 / 0.73M vs T14 depth 22 / 2.36M
  var physC = Math.max(0, host.physCores | 0);
  var lowCores = (physC > 1) ? (S.cores < physC) : (S.cores >= 10 && S.cores <= 12);
  if (lowCores && maxT > S.cores && !migFlag('threadsTopo4')) {
    var _oldCores = S.cores;
    S.cores = maxT;
    try { enginePrefSet(S.cores, S.hashMB); } catch (eTT0) {}
    try { save(); } catch (eTT) {}
    try { console.log('[threads] topo migrate ' + _oldCores + ' -> ' + maxT); } catch (eTT2) {}
  }

  var factoryT = (host.threadsDefault >= 1 && host.threadsDefault <= maxT) ? host.threadsDefault : maxT;
  if (factoryT < MIN_THREADS) factoryT = Math.min(maxT, MIN_THREADS);
  if (!(S.cores >= MIN_THREADS)) { S.cores = factoryT; enginePrefSet(S.cores, S.hashMB); save(); }
  var effT = Math.max(Math.min(MIN_THREADS, maxT), Math.min(S.cores, maxT));
  // Same rule as hash: never keep a stored thread count the host will silently clamp
  // (old profiles could hold 10/12 on an 8-core machine while the picker showed 8).
  if (S.cores !== effT) {
    S.cores = effT;
    try { enginePrefSet(S.cores, S.hashMB); } catch (eT1) {}
    try { save(); } catch (eT2) {}
    try { applyEngineConfig(); } catch (eT3) {}
  }
  var html = '';
  for (var t = Math.min(MIN_THREADS, maxT); t <= maxT; t++) {
    html += '<option value="' + t + '"' + (t === effT ? ' selected' : '') + '>' + t + '</option>';
  }
  els.sel_cores.innerHTML = html;

  if (els.coresHint)
    els.coresHint.textContent = T('coresHint')
      .replace('{n}', String(host.cpu || 0)).replace('{m}', String(maxT));

  // Measured 2026-11-05: with 8 threads + mix9svq, 512 MB hash is actually the most accurate - same position, same 30 s:
  // 512 MB completed depth 31 (wrapped up at 28.1 s), 1024/1536 MB only reached 24-28 ply with more nodes.
  // So default to 512 MB and one-time migrate the legacy leftover 'auto-upgrade to 1024' and larger values.
  var memMB = host.memMB | 0;
  var maxH = 4096;
  var hs = [128, 256, 512, 1024, 1536, 2048, 2560, 3072, 3584, 4096];

  // RAM-aware hash cap: grey out any option the machine cannot feed.
  // cap = min(4GB hard limit, 80% of RAM, RAM minus 2GB system reserve).
  var capMB = maxH;
  if (memMB > 0) {
    var byPct = Math.floor(memMB * 0.8);
    var byRes = Math.max(0, memMB - 2048);
    capMB = Math.min(maxH, byPct, byRes);
  }
  // Older builds forced 1024 down to 512 and values below 2048 up to 2048; here only the 'old default' is rolled back once.
  if (!migFlag('hashTuned512') && S.hashMB > 512 && S.hashMB <= capMB) {
    S.hashMB = 512;
    enginePrefSet(S.cores, S.hashMB);
    save();
  }
  var effH = (S.hashMB && hs.indexOf(S.hashMB) >= 0 && S.hashMB <= capMB)
    ? S.hashMB
    : (hs.filter(function (h) { return h <= Math.min(capMB, 512); }).pop() || 512);
  if (!S.hashMB) { S.hashMB = Math.min(512, capMB); enginePrefSet(S.cores, S.hashMB); save(); effH = S.hashMB; }
  // Keep the stored value equal to what the dropdown shows and what the host will use:
  // a stale/unsupported/over-cap value used to stay in S.hashMB while the UI showed the
  // fallback, so the picker and the engine disagreed. Clamp visibly and re-apply.
  if (S.hashMB !== effH) {
    S.hashMB = effH;
    try { enginePrefSet(S.cores, S.hashMB); } catch (eH1) {}
    try { save(); } catch (eH2) {}
    try { applyEngineConfig(); } catch (eH3) {}
  }
  els.sel_hash.innerHTML = hs.map(function (h) {
    var off = (h > capMB);
    return '<option value="' + h + '"' + (h === effH ? ' selected' : '') +
           (off ? ' disabled' : '') + '>' + h + ' MB</option>';
  }).join('');
  G.hashEffMB = effH;

  if (S.hashMul !== undefined) { delete S.hashMul; save(); }
  renderHashInfo();

  fillVariantSelect();
  var wOpt = weightsPrefGet() || defaultWeightsMode();
  if (els.sel_weights) {
    els.sel_weights.innerHTML =
      '<option value="nnue"' + (wOpt === 'nnue' ? ' selected' : '') + '>' + T('wNnue') + '</option>' +
      '<option value="classic"' + (wOpt === 'classic' ? ' selected' : '') + '>' + T('wClassic') + '</option>';
  }

  var CR_LABELS = ['cr2', 'cr2l3', 'cr3', 'cr3l4', 'cr4', 'crFull'];
  var crNow = (S.candRange >= 0 && S.candRange <= 5) ? S.candRange : 3;
  S.candRange = crNow;
  if (els.sel_candRange) {
    els.sel_candRange.innerHTML = CR_LABELS.map(function (k, i) {
      return '<option value="' + i + '"' + (i === crNow ? ' selected' : '') + '>' + T(k) + '</option>';
    }).join('');
    els.sel_candRange.title = T('candRangeHint');
  }
  if (els.multiPvHint) els.multiPvHint.textContent = T('multiPvHint');
  if (!migFlag('multiPv3') && (S.nbest === undefined || S.nbest === 4)) { S.nbest = 3; save(); }
  var mpNow = Math.max(1, Math.min(8, Math.round(+S.nbest || 3)));
  S.nbest = mpNow;
  if (els.sel_multiPv) {
    var mpOpts = [];
    for (var mi = 1; mi <= 8; mi++) {
      mpOpts.push('<option value="' + mi + '"' + (mi === mpNow ? ' selected' : '') + '>' + mi + T('multiPvUnit') + '</option>');
    }
    els.sel_multiPv.innerHTML = mpOpts.join('');
  }
  var MD_OPTS = [0, 24, 32, 40, 48, 56, 64, 72, 88, 100];
  var mdNow = S.maxDepth;
  if (!(mdNow === 0 || (mdNow >= 4 && mdNow <= 128))) mdNow = 100;
  S.maxDepth = mdNow;
  if (els.sel_maxDepth) {
    els.sel_maxDepth.innerHTML = MD_OPTS.map(function (v) {
      return '<option value="' + v + '"' + (v === mdNow ? ' selected' : '') + '>' +
             (v ? String(v) : T('mdNone')) + '</option>';
    }).join('');
    selSyncCustom(els.sel_maxDepth, mdNow, function (x) { return String(x); });
  }
  if (els.inp_maxDepth) els.inp_maxDepth.value = mdNow ? String(mdNow) : '';
  // Finalised 2026-10-30 (user): 16 / 64 / 128 / 256 / 512 / 768 / 1024 M, 0 = unlimited;
  // the input box accepts 0.1~4096.0 M, default unlimited.
  var MN_OPTS = [0, 16000000, 64000000, 128000000, 256000000, 512000000, 768000000, 1024000000];
  var mnNow = S.maxNodes;
  if (!(mnNow === 0 || (mnNow >= 100000 && mnNow <= 4096000000))) mnNow = 0;
  S.maxNodes = mnNow;
  if (els.sel_maxNodes) {
    els.sel_maxNodes.innerHTML = MN_OPTS.map(function (v) {
      return '<option value="' + v + '"' + (v === mnNow ? ' selected' : '') + '>' +
             (v ? (v / 1000000) + 'M' : T('mnNone')) + '</option>';
    }).join('');
    selSyncCustom(els.sel_maxNodes, mnNow, function (x) { return (x / 1000000) + 'M'; });
  }
  if (els.inp_maxNodes) els.inp_maxNodes.value = mnNow ? String(+(mnNow / 1000000).toFixed(1)) : '';

  applyEngineConfig();
}

function boot() {
  grab();

  if (els.t_ver) els.t_ver.textContent = 'v' + APP_VERSION;
  LocalAI.boot();

  try {
    try { localStorage.removeItem('gbcalc.settings.link.v1'); } catch (eOld) {}   // legacy link key
    var st = JSON.parse(localStorage.getItem(settingsKey()) || '{}');
    for (var k in st) if (S.hasOwnProperty(k)) S[k] = st[k];
    var rgBoot = loadRuleGlobal();
    if (rgBoot != null) S.rule = rgBoot;

    if (S.mode !== 'pve' && S.mode !== 'place' && S.mode !== 'endgame') S.mode = 'place';

    if (st.aiB === undefined && st.aiW === undefined && st.side !== undefined) {
      setAiSides(st.side !== 'b', st.side !== 'w');
    } else {
      setAiSides(S.aiB, S.aiW);
    }

    if (aiVsAi()) S.paused = false;
  } catch (e) {}

  // Move numbers are the default now, so switch existing profiles on once.
  if (!migFlag('showNumOn')) { S.showNum = true; try { save(); } catch (eSN) {} }
  // First launch should show only the Engine Dashboard card by default (user decision):
  // an older config forced the setup / analysis cards open; converge once here to show only the engine dashboard.
  if (!migFlag('cardsEngineOnly')) {
    try {
      var cv0 = cardVis();
      cv0.engine = 1; cv0.setup = 0; cv0.analysis = 0;
      save();
    } catch (eCV) {}
  }
  // 2026-11-04 (user): Coach View was removed entirely in 4.51 (button removed from the card), S.coach is always false
  // - even if an old config had it on, the square heat layer is never drawn on the board again.
  S.coach = false;

  if (!G.board) G.board = newBoard();
  enginePrefEnsure();    // seed the engine key from legacy saves (one-time)
  enginePrefApplyToS();  // threads/hash: the engine key is the source of truth
  prefsApplyToS();       // remaining global prefs as fallback
  try { applyFontVars(); } catch (eFontBoot) {}
  initPanels();
  applyLayout();
  try { applyFontPrefs(); layoutBoard(); } catch (eFontBoot2) {}
  try { syncPinKeys(); } catch (e) {}
  try { applyShowOptions(); } catch (eSO) {}

  wireColors();
  wireCards();
  wireAnalysis();

  els.board.addEventListener('click', onBoardClick);

  els.board.addEventListener('contextmenu', function (ev) {
    ev.preventDefault();
    if (G.review) { rvGoTo(G.review.k - 1); return; }
    undoOne();
  });
  bindBoardHover();
  rtWheelIsolate();
  window.addEventListener('resize', function () {
    fitFont(); syncResponsiveDock(); layoutBoard(); visLayout();
  });
  if (window.ResizeObserver) new ResizeObserver(function () { fitFont(); layoutBoard(); }).observe(els.boardWrap);

  if (els.btn_lang) els.btn_lang.onclick = function () { toggleLangNow(); };

  els.btn_pause.onclick = function () {

    if (aiVsAi()) {
      S.paused = !S.paused;
      save();
      refreshUI();
      if (!S.paused) maybeAi();
      return;
    }
    if (G.busy) { S.paused = true; save(); refreshUI(); return; }
    if (S.paused) { S.paused = false; save(); refreshUI(); maybeAi(); return; }
    aiAssistOnce();
  };
  els.btn_prev.onclick = stepBack;
  els.btn_next.onclick = stepForward;

  els.btn_reset.onclick = function () {
    if (G.moves.length >= 2) {
      var rec = { ts: Date.now(), src: 'local', rule: S.rule, side: S.side,
                  moves: G.moves.map(function (m) { return [m.x, m.y, m.c]; }) };

      if (S.egLocked && S.egBase && S.egBase.length) {
        rec.eg = true; rec.egLen = S.egBase.length;
      }
      addRecord(rec);
      renderDrawer();
    }

    var restartSpam = noteRestartSpam();
    resetGame(false);
    openStart();
    refreshUI();

    if (!restartSpam) maybeAi();
  };
  els.btn_save.onclick = savePos;
  els.btn_save_rv.onclick = savePos;

  els.btn_rot.onclick = function () { layoutApply(ROT_CW); };

  els.btn_shift.onclick = function (e) {
    e.stopPropagation();
    els.mirrorPop.hidden = true;
    els.shiftPop.hidden = !els.shiftPop.hidden;
  };
  els.btn_mirror.onclick = function (e) {
    e.stopPropagation();
    els.shiftPop.hidden = true;
    els.mirrorPop.hidden = !els.mirrorPop.hidden;
  };
  els.btn_mv_fv.onclick = function () { layoutApply(FLIP_H); };
  els.btn_mv_fh.onclick = function () { layoutApply(FLIP_V); };
  els.btn_mv_d1.onclick = function () { layoutApply(DIAG_1); };
  els.btn_mv_d2.onclick = function () { layoutApply(DIAG_2); };
  els.btn_mv_up.onclick = function () { layoutApply(SHIFT_U); };
  els.btn_mv_down.onclick = function () { layoutApply(SHIFT_D); };
  els.btn_mv_left.onclick = function () { layoutApply(SHIFT_L); };
  els.btn_mv_right.onclick = function () { layoutApply(SHIFT_R); };
  els.btn_mv_close.onclick = function () { els.mirrorPop.hidden = true; };
  els.btn_shift_close.onclick = function () { els.shiftPop.hidden = true; };
  document.addEventListener('click', function (e) {
    if (els.mirrorPop && !els.mirrorPop.hidden &&
        !els.mirrorPop.contains(e.target) && e.target !== els.btn_mirror) {
      els.mirrorPop.hidden = true;
    }
    if (els.shiftPop && !els.shiftPop.hidden &&
        !els.shiftPop.contains(e.target) && e.target !== els.btn_shift) {
      els.shiftPop.hidden = true;
    }
  });
  footPopsWatch();   // Pop-up open/close -> other in-row keys hide + re-layout the key row

  // Review key: directly launch the companion Review Analysis program (separate exe / separate engine process)
  els.btn_review.onclick = function () { tellHost({ type: 'openReviewApp' }); };

  function linkVisMutex() {  }
  if (els.btn_link) els.btn_link.onclick = function () { tellHost({ type: 'openLink' }); };

  if (els.btn_vis) els.btn_vis.onclick = function () { tellHost({ type: 'openVis' }); };
  els.btn_ten.onclick = function () { if (openActive() && OPEN.kind === 'tar') startTenCall(); };

  if (els.btn_balcall) els.btn_balcall.onclick = function () { balCallTen(); };

  if (els.yamaDecl && !els.yamaDecl.childElementCount) {
    for (var dk = 1; dk <= 10; dk++) {
      var db = document.createElement('button');
      db.className = 'btn';
      db.textContent = String(dk);
      (function (k) { db.onclick = function () { declareYamaN(k); }; })(dk);
      els.yamaDecl.appendChild(db);
    }
  }

  if (els.btn_tara_yes) els.btn_tara_yes.onclick = function () { doTaraSwap(false); };
  if (els.btn_tara_no) els.btn_tara_no.onclick = function () {
    if (openActive() && OPEN.phase === 'swapask') {
      OPEN.phase = null; openHint(); refreshUI(); maybeAi();
    }
  };

  els.btn_swap_first.onclick = function () { if (OPEN && OPEN.choice) chooseSwapSide('b'); };
  els.btn_swap_second.onclick = function () { if (OPEN && OPEN.choice) chooseSwapSide('w'); };

  if (els.btn_history) els.btn_history.onclick = function () { openDrawer('hist'); };

  wireDrawer();
  wireAbout();

  els.btn_copy.onclick = function () {
    els.inp_code.value = buildCode();
    els.inp_code.select();
    try { document.execCommand('copy'); } catch (e) {}
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(els.inp_code.value).catch(function () {});
    }
    tellHost({ type: 'copy', text: els.inp_code.value });
    setStat(null, T('copied'));
  };
  els.btn_paste.onclick = function () {

    if (HOST) tellHost({ type: 'paste' });
    if (navigator.clipboard && navigator.clipboard.readText) {
      navigator.clipboard.readText().then(applyCodeText)
        .catch(function () { if (!HOST) els.inp_code.focus(); });
    } else if (!HOST) {
      els.inp_code.focus();
    }
  };
  // No separate Load button any more: paste loads straight away, and Enter loads a typed code.
  if (els.inp_code && !els.inp_code.__codeEnter) {
    els.inp_code.__codeEnter = 1;
    els.inp_code.addEventListener('keydown', function (ev) {
      if (ev.key !== 'Enter' || ev.shiftKey) return;
      ev.preventDefault();
      loadFromCode(els.inp_code.value);
    });
    // Ctrl+V into the box shows the position immediately (the browser inserts after this event).
    els.inp_code.addEventListener('paste', function () {
      setTimeout(function () { applyCodeText(els.inp_code.value); }, 0);
    });
  }

  els.seg_mode.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    S.mode = b.getAttribute('data-mode');
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) { x.classList.toggle('on', x === b); });

    if (S.mode === 'endgame') { S.egLocked = false; S.egBase = null; }
    save();

    if (S.mode === 'place' || S.mode === 'endgame') { G.heat = []; G.nums = []; }
    refreshUI();
    paint();

    if (S.mode === 'endgame') setStat(null, S.egLocked ? T('egDashLocked') : T('egDash'));
    if (S.mode === 'pve') { refreshCoach(); maybeAi(); }
  };

  els.btn_eg_ok.onclick = function () {
    if (S.egLocked) {
      S.egLocked = false; S.egBase = null;
      setStat(null, T('egDash'));
    } else {
      S.egBase = G.moves.map(function (m) { return [m.x, m.y, m.c]; });
      S.egLocked = true;
      S.mode = 'place';
      [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
        x.classList.toggle('on', x.getAttribute('data-mode') === 'place');
      });
      setStat(null, T('egDashLocked'));
    }
    save(); refreshUI();
  };
  els.btn_eg_seq.onclick = function () { S.egSeq = true; save(); refreshUI(); };
  els.btn_eg_free.onclick = function () { S.egSeq = false; save(); refreshUI(); };
  els.btn_eg_b.onclick = function () { S.egColor = 1; save(); refreshUI(); };
  els.btn_eg_w.onclick = function () { S.egColor = 2; save(); refreshUI(); };

  function aiSideToggle(key) {

    if (linkSessionOn() && LINK_CFG_LAST) {
      setAiSides(LINK_CFG_LAST.aiB === true, LINK_CFG_LAST.aiW === true);
      syncSideUI(); syncAiSidePop(); refreshUI();
      setStat(null, T('statLinkSideOwn') ||
        '连线会话中：AI 执子由连线窗控制，已同步回连线档');
      return;
    }
    var bOn = (key === 'b') ? !S.aiB : S.aiB;
    var wOn = (key === 'w') ? !S.aiW : S.aiW;
    setAiSides(bOn, wOn);

    if (S.mode !== 'pve') S.mode = 'pve';
    save();
    S.paused = false;
    try { window.chrome && window.chrome.webview &&
      window.chrome.webview.postMessage({ type: 'aiSide', b: bOn, w: wOn, mode: S.mode }); } catch (e) {}

    if (aiVsAi()) S.paused = false;

    coachPauseByAiVsAi();
    syncSideUI();
    syncAiSidePop();
    save();
    refreshUI();
    refreshCoach();

    noteSideSwitch();

    if (!openActive()) maybeAi();
  }
  els.seg_side.onclick = function (e) {
    var b = e.target.closest('button'); if (!b) return;
    var key = b.getAttribute('data-ai');
    if (!key) return;
    aiSideToggle(key);
  };

  function syncAiSidePop() {
    if (els.ai_side_b) els.ai_side_b.classList.toggle('on', !!S.aiB);
    if (els.ai_side_w) els.ai_side_w.classList.toggle('on', !!S.aiW);
    if (els.num_turn2) els.num_turn2.value = turnSecs();
  }
  if (els.ai_side_b) els.ai_side_b.onclick = function () { aiSideToggle('b'); };
  if (els.ai_side_w) els.ai_side_w.onclick = function () { aiSideToggle('w'); };
  if (els.num_turn2) {
    els.num_turn2.onchange = function () { setTurn(els.num_turn2.value); };
  }
  if (els.btn_aiside) {
    els.btn_aiside.onclick = function (e) {
      e.stopPropagation();
      if (els.aiSidePop) {
        var willOpen = els.aiSidePop.hidden;
        els.aiSidePop.hidden = !els.aiSidePop.hidden;

        if (willOpen && !S.aiB && !S.aiW && !linkSessionOn()) {
          setAiSides(true, false);
          if (aiVsAi()) S.paused = false;
          syncSideUI(); save(); refreshUI(); refreshCoach();
          if (!openActive()) maybeAi();
        }
        syncAiSidePop();
        els.btn_aiside.classList.toggle('on', !els.aiSidePop.hidden);
      }
    };
  }
  if (els.btn_ai_close) {
    els.btn_ai_close.onclick = function () {
      if (els.aiSidePop) els.aiSidePop.hidden = true;
      if (els.btn_aiside) els.btn_aiside.classList.remove('on');
    };
  }

  function turnSecs() { return +(S.turnMs / 1000).toFixed(3); }
  function setTurn(v) {

    var secs = Math.round((+v || 2) * 1000) / 1000;
    secs = Math.max(0.2, Math.min(300, secs));
    S.turnMs = Math.round(secs * 1000);
    els.num_turn.value = String(secs);
    if (els.num_turn2) els.num_turn2.value = String(secs);
    save();
  }
  els.num_turn.onchange = function () { setTurn(els.num_turn.value); };
  els.sel_rule.onchange = function () {
    var prev = +S.rule;
    S.rule = +els.sel_rule.value; save(); applyRuleHint();
    saveRuleGlobal(S.rule);
    if (linkSessionOn()) tellHost({ type: 'linkCfgSync', rule: +S.rule });
    if (+S.rule === prev) { refreshUI(); return; }

    if (G.moves.length) {
      if (openActive()) OPEN = null;
      G.heat = []; G.nums = []; G.coach = [];
      forbiddenMarksInvalidate();
      recomputeOver();
      refreshUI();
      paint();
      setStat(null, T('ruleKept').replace('{r}', ((I18N[S.lang].ruleName || {})[+S.rule]) || ''));
      refreshCoach();
      if (!G.over) maybeAi();
      return;
    }
    resetGame(false); openStart(); refreshUI();
  };

  if (linkSessionOn()) tellHost({ type: 'linkCfgSync', rule: +S.rule });
  els.sel_cores.onchange = function () {
    S.cores = Math.max(MIN_THREADS, +els.sel_cores.value | 0);
    enginePrefSet(S.cores, S.hashMB);   // explicit user change -> write the engine key
    save(); applyEngineConfig();
  };
  els.sel_hash.onchange = function () {
    S.hashMB = +els.sel_hash.value;
    enginePrefSet(S.cores, S.hashMB);   // explicit user change -> write the engine key
    save(); applyEngineConfig();

    renderHashInfo();
  };
  if (els.sel_variant) els.sel_variant.onchange = function () {
    S.variant = els.sel_variant.value || '';
    variantPrefSet(S.variant);
    try { fillVariantSelect(); } catch (eV) {}
    applyEngineConfig();
  };
  if (els.sel_candRange) els.sel_candRange.onchange = function () {
    S.candRange = +els.sel_candRange.value; save(); applyEngineConfig();
  };
  if (els.sel_multiPv) els.sel_multiPv.onchange = function () {
    S.nbest = Math.max(1, Math.min(8, Math.round(+els.sel_multiPv.value || 3)));
    els.sel_multiPv.value = String(S.nbest);
    if (els.num_nbest) els.num_nbest.value = String(S.nbest);
    save();
  };
  if (els.inp_maxDepth) {
    els.inp_maxDepth.value = S.maxDepth ? String(S.maxDepth) : '';
    els.inp_maxDepth.onchange = els.inp_maxDepth.onblur = function () {
      var raw = String(els.inp_maxDepth.value || '').trim();
      var v;
      if (raw === '' || raw === '0') v = 0;
      else {
        v = parseInt(raw, 10);
        if (!isFinite(v)) v = 72;
        if (v > 0 && v < 4) v = 4;
        if (v > 128) v = 128;
      }
      els.inp_maxDepth.value = v ? String(v) : '';
      S.maxDepth = v;
      selSyncCustom(els.sel_maxDepth, v, function (x) { return String(x); });
      save(); applyEngineConfig();
    };
  }
  if (els.inp_maxNodes) {
    els.inp_maxNodes.value = S.maxNodes ? String(+(S.maxNodes / 1000000).toFixed(1)) : '';
    els.inp_maxNodes.onchange = els.inp_maxNodes.onblur = function () {
      var raw = String(els.inp_maxNodes.value || '').trim();
      var m;
      if (raw === '' || raw === '0') m = 0;
      else {
        m = parseFloat(raw);
        if (!isFinite(m) || m <= 0) m = 0.1;
        if (m > 4096) m = 4096;
        m = Math.round(m * 10) / 10;
      }
      els.inp_maxNodes.value = m ? String(m) : '';
      S.maxNodes = Math.round(m * 1000000);
      selSyncCustom(els.sel_maxNodes, S.maxNodes, function (x) { return (x / 1000000) + 'M'; });
      save(); applyEngineConfig();
    };
  }
  if (els.sel_maxDepth) els.sel_maxDepth.onchange = function () {
    var v = +els.sel_maxDepth.value;
    S.maxDepth = v;
    if (els.inp_maxDepth) els.inp_maxDepth.value = v ? String(v) : '';
    save(); applyEngineConfig();
  };
  if (els.sel_maxNodes) els.sel_maxNodes.onchange = function () {
    var v = +els.sel_maxNodes.value;
    S.maxNodes = v;
    if (els.inp_maxNodes) els.inp_maxNodes.value = v ? String(+(v / 1000000).toFixed(1)) : '';
    save(); applyEngineConfig();
  };
  if (els.sel_weights) els.sel_weights.onchange = function () {
    var v = els.sel_weights.value;
    if (v !== 'nnue' && v !== 'classic') return;
    S.weights = v;
    weightsPrefSet(v);
    save(); applyEngineConfig();
  };

  if (els.chk_coach) els.chk_coach.onchange = function () {
    S.coach = !!els.chk_coach.checked; save();
    if (S.coach) { evalQuietAi(); refreshCoach().then(paint); }
    else { clearCoach(); paint(); }
  };
  els.chk_num.onchange = function () { S.showNum = !!els.chk_num.checked; save(); paint(); };
  if (els.chk_log) els.chk_log.onchange = function () { S.logOn = !!els.chk_log.checked; save(); applyShowOptions(); };
  if (els.chk_code) els.chk_code.onchange = function () { S.codeOn = !!els.chk_code.checked; save(); applyShowOptions(); };
  if (els.chk_coord) els.chk_coord.onchange = function () { S.coordOn = !!els.chk_coord.checked; save(); paint(); };

  els.btn_bgThink.onclick = function () {
    S.bgThink = !S.bgThink; save();
    if (els.btn_bgThink) {
      els.btn_bgThink.classList.toggle('on', !!S.bgThink);
      els.btn_bgThink.setAttribute('aria-pressed', S.bgThink ? 'true' : 'false');
    }
    bgThinkHintSync();
    if (S.bgThink) { bgThinkIntroOnce(); }
    else { bgThinkStop(); bgThinkHaltEngine(); }
  };

  // Dynamic Time in the main window's Game Setup did not respond (user report):
  // the Settings window wired #btn_dynTime in wireSetSetup, the main window wired only btn_bgThink -
  // the same switch was 'dead' in the main window (clicking did not change S.dynTime). Add the main-window binding here;
  // save() broadcasts mainSync and the Settings window follows automatically.
  if (els.btn_dynTime) els.btn_dynTime.onclick = function () {
    S.dynTime = (S.dynTime === false);
    save();
    syncSetSetup();
  };

  els.chk_preview.onchange = function () { S.previewOn = !!els.chk_preview.checked; save(); paint(); };

  if (els.btn_live) els.btn_live.onclick = liveAnaToggle;

  els.btn_save_rv.onclick = savePos;

  els.num_turn.value = turnSecs();
  els.sel_rule.value = String(S.rule);
  if (els.chk_coach) els.chk_coach.checked = !!S.coach;
  els.chk_num.checked = !!S.showNum;
  if (els.chk_log) els.chk_log.checked = S.logOn !== false;
  if (els.chk_code) els.chk_code.checked = S.codeOn !== false;
  if (els.chk_coord) els.chk_coord.checked = S.coordOn !== false;
  if (els.btn_nums) els.btn_nums.onclick = function () {
    S.showNum = !S.showNum;
    if (els.chk_num) els.chk_num.checked = !!S.showNum;
    try { save(); } catch (eNM) {}
    paint();
    syncTrainerNumBtn();
  };
  syncTrainerNumBtn();
  els.chk_preview.checked = S.previewOn !== false;
  if (els.btn_bgThink) {
    els.btn_bgThink.classList.toggle('on', !!S.bgThink);
    els.btn_bgThink.setAttribute('aria-pressed', S.bgThink ? 'true' : 'false');
  }
  try { bgThinkHintSync(); } catch (eBH) {}
  els.chk_preview.checked = S.previewOn !== false;
  [].forEach.call(els.seg_mode.querySelectorAll('button'), function (b) { b.classList.toggle('on', b.getAttribute('data-mode') === S.mode); });
  syncSideUI();
  restoreGame();

  // Shortcuts: Ctrl+C / Ctrl+V copy/paste a position; N clear board; A/Left back 1; D/Right forward 1;
  // W/Up forward 5; S/Down back 5; Q rotate CCW 90; E rotate CW 90; Z move numbers; X coordinates; C analysis data; Space start/pause analysis
  document.addEventListener('keydown', function (e) {
    if (RVA_MODE || RVC_MODE) return;
    var tg = e.target;
    if (tg && /^(INPUT|TEXTAREA|SELECT)$/.test(tg.tagName)) return;
    var k = String(e.key || '').toLowerCase();
    var mod = e.ctrlKey || e.metaKey;
    if (mod && !e.altKey) {
      if (!HOST) return;
      if (k === 'c') {
        e.preventDefault();
        var code = buildCode();
        var cnt = G.moves.length;
        if (!code || !cnt) { setStat(null, T('codeCopyEmpty')); return; }
        try { tellHost({ type: 'copy', text: code }); } catch (eC) {}
        setStat(null, T('codeCopied').replace('{n}', cnt));
      } else if (k === 'v') {
        e.preventDefault();
        try { tellHost({ type: 'paste' }); } catch (eP) {}
      }
      return;
    }
    if (mod || e.altKey) return;
    if (openActive()) return;
    if (e.code === 'Space' || e.key === ' ') {
      e.preventDefault();
      try { liveAnaToggle(); } catch (eLA) {}
      return;
    }
    if (G.review) return;
    var fwdArrows = !!(G.fwd && G.fwd.on && G.fwd.line && G.fwd.line.length);
    if (e.key === 'ArrowLeft' || k === 'a') {
      if (e.key === 'ArrowLeft' && fwdArrows) return;
      e.preventDefault(); undoOne(); refreshUI(); return;
    }
    if (e.key === 'ArrowRight' || k === 'd') {
      if (e.key === 'ArrowRight' && fwdArrows) return;
      e.preventDefault(); redoOne(); return;
    }
    if (e.key === 'ArrowUp' || k === 'w') {
      if (e.key === 'ArrowUp' && fwdArrows) return;
      e.preventDefault();
      for (var w5 = 0; w5 < 5 && G.redo.length; w5++) redoOne();
      return;
    }
    if (e.key === 'ArrowDown' || k === 's') {
      if (e.key === 'ArrowDown' && fwdArrows) return;
      e.preventDefault();
      for (var s5 = 0; s5 < 5 && G.moves.length; s5++) undoOne();
      refreshUI();
      return;
    }
    if (k === 'n') {
      e.preventDefault();
      if (layoutAlive()) { resetGame(false); refreshUI(); }
      return;
    }
    if (k === 'q') { e.preventDefault(); layoutApply(ROT_CCW); return; }
    if (k === 'e') { e.preventDefault(); layoutApply(ROT_CW); return; }
    if (k === 'z') {
      e.preventDefault();
      if (els.btn_nums) els.btn_nums.click();
      else { S.showNum = !S.showNum; save(); paint(); }
      return;
    }
    if (k === 'x') {
      e.preventDefault();
      S.coordOn = S.coordOn === false;
      if (els.chk_coord) els.chk_coord.checked = S.coordOn !== false;
      save(); paint();
      return;
    }
    if (k === 'c') {
      e.preventDefault();
      S.anaData = S.anaData === false;
      save(); paint();
      setStat(null, S.anaData ? T('anaDataOn') : T('anaDataOff'));
      return;
    }
  });

  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onHostMsg(ev); } finally { tellHostDefer = false; }
    });
    // At startup read back the host's atomically-written micro-state; apply it only if newer than localStorage.
    try { tellHost({ type: 'stateLoad' }); } catch (eSL) {}
  } else {
    buildSelects();
  }

  function onHostMsg(ev) {
    var m = ev.data; if (!m) return;

    // the settings window pushed a patch through the host relay
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSS) {} return; }
    // Host-read micro-state (the atomically written copy). Apply only if newer than the page's current state,
    // otherwise stones the user placed after boot would be overwritten by an old snapshot.
    if (m.type === 'stateLoaded') {
      try { if (window.__gbApplyState) window.__gbApplyState(m.data); } catch (eSt) {}
      return;
    }
    // Thread benchmark results also go to the main window: if the Settings window is closed midway, the result still lands and applies
    if (m.type === 'engineOut' || m.type === 'engineAck' || m.type === 'engineAsk') {
      try { LocalAI.relay(m); } catch (e) {}
      return;
    }
    if (m.type === 'host') {
      G.host = {
        cpu: m.cpu || 4, threadsDefault: m.threadsDefault || 2, threadsMax: m.threadsMax || 3,
        memMB: m.memMB || 0, native: !!m.native,
        // Host-persisted user engine prefs (0 = never set); buildSelects treats them as truth.
        userThreads: m.userThreads | 0, userHashMB: m.userHashMB | 0,

        physCores: m.physCores || 0, memAvailMB: m.memAvailMB || 0,
        cpuName: m.cpuName || '', variant: m.variant || ''
      };
      if (typeof m.avx2 === 'boolean') {
        G.host.sse = !!m.sse; G.host.avx2 = !!m.avx2; G.host.avx512 = !!m.avx512;
        G.host.avx512vnni = !!m.avx512vnni; G.host.avxvnni = !!m.avxvnni;
      }
      G.host.variantBench = m.variantBench || '';
      buildSelects();
    } else if (m.type === 'sysInfo') {

      G.sysInfo = m;
      renderSysInfo();
      refreshAboutSys();
    } else if (m.type === 'sysMem') {

      if (G.sysInfo) {
        G.sysInfo.memTotalMB = m.memTotalMB | 0;
        G.sysInfo.memAvailMB = m.memAvailMB | 0;
        G.sysInfo.memLoad = m.memLoad | 0;
      }
      renderSysInfo();
      renderHashInfo();
      refreshAboutSys();
    } else if (m.type === 'external') {
      ingestExternal(m.payload || '');
    } else if (m.type === 'linkPos') {

      try { linkIngest(JSON.parse(m.payload || '{}')); } catch (e) {}
    } else if (m.type === 'linkOn') {
      setLinkMode(!!m.on);
    } else if (m.type === 'linkClosed' || m.type === 'visClosed') {

      if (typeof linkVisMutex === 'function') linkVisMutex('none');
    } else if (m.type === 'linkCfg') {

      LINK_CFG_LAST = m;
      var cfgChanged = false;
      if (typeof m.aiB === 'boolean' && typeof m.aiW === 'boolean') {
        var sidesChanged = (S.aiB !== m.aiB || S.aiW !== m.aiW);

        setAiSides(m.aiB, m.aiW);
        if (typeof syncAiSidePop === 'function') syncAiSidePop();
        if (typeof syncSideUI === 'function') syncSideUI();
        if (sidesChanged) {
          cfgChanged = true;

        }
      }

      if (m.turnMs >= 500 && m.turnMs <= 300000 && S.turnMs !== m.turnMs) {
        S.turnMs = m.turnMs; if (els.num_turn) els.num_turn.value = turnSecs(); cfgChanged = true;
      }

      if (m.rule >= 0 && m.rule <= 2 && +S.rule !== +m.rule && els.sel_rule) {
        els.sel_rule.value = String(+m.rule);
        els.sel_rule.onchange();
      }
      S.linkAuto = !!m.auto; if (m.clicks) S.linkClicks = m.clicks;
      save(); if (cfgChanged) refreshUI();
    } else if (m.type === 'linkTip') {

      var lkst = document.getElementById('lkStatus');
      if (lkst) lkst.textContent = m.txt || '';
    } else if (m.type === 'linkBalance') {

      if (m.kind === 'bal' || m.kind === 'bal1' || m.kind === 'bal2') { if (els.btn_an_bal) els.btn_an_bal.click(); }
      setStat(null, T('statLinkBal') || '连线：平衡计算已在主窗进行');
    } else if (m.type === 'historyInbox') {
      var t = m.text || '';
      if (t.charAt(0) === '"') { try { t = JSON.parse(t); } catch (e) {} }
      ingestExternal(t);
    } else if (m.type === 'clip') {
      var clipTxt = (m.text == null) ? '' : String(m.text);
      var clipMoves = null;
      try { clipMoves = parseCodeStrict(clipTxt); } catch (eCV) { clipMoves = null; }
      if (!clipTxt.trim()) {
        setStat(null, T('clipEmpty'));
      } else if (!clipMoves || !clipMoves.length) {
        // Invalid position code: do not change the board, only show a hint in the engine dashboard's log box
        setStat(null, T('codePasteBad'));
      } else {
        applyCodeText(clipTxt);
        setStat(null, T('codePasted').replace('{n}', clipMoves.length));
      }
    } else if (m.type === 'histTxt') {

      importHist(m.text == null ? '' : String(m.text));
    } else if (m.type === 'histExported') {

      setStat(null, T('expDone').replace('{n}', String(m.n || 0)));
    } else if (m.type === 'testHistRoundtrip') {

      try { testHistExport(); }
      catch (e) { tellHost({ type: 'dbg', where: 'hook-threw', err: String((e && e.stack) || e) }); }
    } else if (m.type === 'testHistNowImport') {

      pickImport();
    } else if (m.type === 'testOpenReview') {

      openReviewWindow(TEST_RV_RECORD, true);
    } else if (m.type === 'testSavePos') {

      savePos();
    } else if (m.type === 'testAiBoth') {

      testAiBoth();
    }
  }

  function testAiBoth() {
    var rep = function (tag) {
      tellHost({
        type: 'testSelfPlay', tag: tag, moves: G.moves.length,
        paused: !!S.paused, mode: S.mode, busy: !!G.busy,
        icon: els.btn_pause ? els.btn_pause.textContent : '',
        disabled: !!(els.btn_pause && els.btn_pause.disabled),
        ai: (S.aiB ? 'B' : '-') + (S.aiW ? 'W' : '-'),
      });
    };
    var bs = els.seg_side.querySelectorAll('button');
    var mb = els.seg_mode.querySelector('button[data-mode="pve"]');
    if (mb && S.mode !== 'pve') mb.click();

    els.num_turn.value = '1';
    els.num_turn.onchange();
    els.btn_reset.click();

    if (S.aiB && S.aiW) bs[0].click();
    if (!S.aiW) bs[1].click();
    if (!S.aiB) bs[0].click();
    rep('start');
    var iv = setInterval(function () { rep('tick'); }, 1000);
    setTimeout(function () { els.btn_pause.click(); rep('click-stop'); }, 9000);
    setTimeout(function () { els.btn_pause.click(); rep('click-resume'); }, 16000);
    setTimeout(function () { clearInterval(iv); rep('end'); }, 24000);
  }

  applyColors();
  applyTheme();
  applyLang();
  layoutBoard();
  refreshUI();

  // state pushed from the settings window while this page was closed
  try {
    var spt = JSON.parse(localStorage.getItem(SETKEY) || 'null');
    if (spt) setPatchApply(spt, false, true);   // appearance comes from the stored snapshot
  } catch (eSP) {}

  // No multiple logos / blank fill on startup (user request):
  // Host mode: the page loads behind a native splash. As soon as boot finishes remove the #boot mask so the first frame is the final UI;
  // once the page's first frame is really composited send painted, and only then does the host start removing the native overlay - so the screen shows
  // only two states, 'one branded splash -> complete UI', with no second logo or theme-colour blank.
  bootDone();
  if (HOST) {
    window.__gbReadySent = true;
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
    var _gbPainted = function () {
      try { window.chrome.webview.postMessage({ type: 'painted' }); } catch (eP2) {}
    };
    // Double rAF: before the first rAF the first frame is not committed, before the second it has been drawn => report painted then.
    if (window.requestAnimationFrame)
      requestAnimationFrame(function () { requestAnimationFrame(function () { setTimeout(_gbPainted, 0); }); });
    else setTimeout(_gbPainted, 120);
  }
  setTimeout(function () { renderDrawer(); }, 0);

  if ([5, 6, 7].indexOf(+S.rule) >= 0 && !G.moves.length) openStart();
  else openHint();

  maybeAi();
}

function bootDone() {
  var b = document.getElementById('boot');
  if (!b) return;
  // Host mode: the page is already hidden behind a native splash, so remove the boot mask directly (no 260 ms fade),
  // making it impossible to see a second logo when the host shows the WebView.
  if (HOST) { if (b.parentNode) b.parentNode.removeChild(b); return; }
  b.classList.add('off');
  setTimeout(function () { if (b.parentNode) b.parentNode.removeChild(b); }, 260);
}

function maybeAi() {

  if (linkSessionOn()) return;

  if (G.sideSettle) return;
  if (RV_MODE || S.mode !== 'pve' || S.paused || G.review || G.over) return;

  if (isAiColor(curColor())) aiMove();
}

function maybeAiForce() {
  if (RV_MODE || S.mode !== 'pve' || S.paused || G.review || G.over) return;
  if (G.sideSettle) return;
  var nb = 0, nw = 0;
  (G.moves || []).forEach(function (mv) {
    if (!mv || mv.length < 3) return;
    if (mv[2] === 1) ++nb; else if (mv[2] === 2) ++nw;
  });
  var turn = (nb <= nw) ? 1 : 2;
  var bakB = S.aiB, bakW = S.aiW;
  if (turn === 1) S.aiB = true; else S.aiW = true;
  aiMove();
  S.aiB = bakB; S.aiW = bakW;
}

function linkBoardFp(bd) {
  var s = '';
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) s += bd[y][x];
  return s;
}

function linkSideToMove(bd) {
  var bn = 0, wn = 0;
  for (var y = 0; y < N; y++) for (var x = 0; x < N; x++) {
    if (bd[y][x] === 1) bn++; else if (bd[y][x] === 2) wn++;
  }
  return (bn <= wn) ? 1 : 2;
}

function linkSay(stZh, stEn, bestCoord) {
  try { tellHost({ type: 'linkStats', st: lkL(stZh, stEn), best: bestCoord || '' }); } catch (e) {}
}

var LINK_LAST_DROP = null;
function linkDropCell(bd, x, y, force) {
  var fp = linkBoardFp(bd);
  if (!force && LINK_LAST_DROP && LINK_LAST_DROP.fp === fp && LINK_LAST_DROP.x === x &&
      LINK_LAST_DROP.y === y && (Date.now() - LINK_LAST_DROP.t) < 10000) return false;
  LINK_LAST_DROP = { fp: fp, x: x, y: y, t: Date.now() };
  adFireAt(x, y, fp, !!force, false);
  return true;
}

var AD_WAITING = false, AD_RETRY_USED = false, AD_REAL_USED = false, AD_FAIL = 0, AD_TIMER = null;
function adConfirmDrop() {
  if (AD_TIMER) { clearTimeout(AD_TIMER); AD_TIMER = null; }
  if (!AD_WAITING) return;
  AD_WAITING = false; AD_RETRY_USED = false; AD_REAL_USED = false; AD_FAIL = 0;
}
function adFireAt(x, y, fp, force, real) {
  AD_WAITING = true;
  AD_RETRY_USED = !!force;
  AD_REAL_USED = !!real;
  if (AD_TIMER) clearTimeout(AD_TIMER);
  AD_TIMER = setTimeout(function () {
    AD_TIMER = null;
    if (!AD_WAITING) return;
    AD_WAITING = false;
    if (!S.linkAuto) return;
    if (!AD_RETRY_USED) {
      AD_RETRY_USED = true;
      linkSay('落子未确认，升级真实输入重试…', 'Drop not confirmed - escalating to real input...', '');
      tellHost({ type: 'linkDrop', x: x, y: y, force: true, real: false });
    } else if (!AD_REAL_USED) {

      AD_REAL_USED = true;
      linkSay('仍未落上，用与真人相同的点击路径重试…', 'Still not dropped - retrying via human-path click...', '');
      tellHost({ type: 'linkDrop', x: x, y: y, force: true, real: true });
    } else {
      AD_FAIL++;
      if (AD_FAIL >= 3) {
        S.linkAuto = false; save();
        linkSay('自动落子连续 3 次未落上 —— 已停机，请检查目标窗口后再打开',
                'Auto-drop failed 3 times - stopped, check the target window', '');

        try { tellHost({ type: 'linkStats', st: '', best: '', auto: false }); } catch (e) {}
      }
    }
  }, 4000);
  tellHost({ type: 'linkDrop', x: x, y: y, force: !!force, real: !!real });
}

var LINK_EVAL_LAST = '';

var LINK_EVAL_BUSY = false, LINK_EVAL_PENDING = '', LINK_EVAL_LASTFP = '', LINK_HAS_FRAME = false;

async function linkEvalSide(bd, side, canDrop) {

  var aiSideHard = (S.aiB || S.aiW) ? (S.aiB ? 1 : 2) : 0;
  if (aiSideHard && side !== aiSideHard) return;
  var rule = engineRule();
  var budget = Math.max(300, S.turnMs || 2000);

  if (canDrop && S.linkAuto && /^[+-]M/.test(LINK_EVAL_LAST)) budget = Math.min(budget, 200);

  if (winPoints(bd, 3 - side, rule).length) budget = Math.round(budget * 1.5);
  else if (openFourPoints(bd, 3 - side, rule).length) budget = Math.round(budget * 1.25);
  linkSay('正在评估我方（' + (side === 1 ? '黑' : '白') + '）…',
          'Evaluating our side (' + (side === 1 ? 'B' : 'W') + ')...', '');
  var r = null;
  try { r = await analyze(budget, 1, null, side, 'tagLinkEval', { board: bd, noPonder: !canDrop }); }
  catch (e) {

    linkSay('评估出错：引擎未连接，正在重试…', 'Eval error: engine offline, retrying...', '');
    return;
  }
  var cs = (r && r.candidates) || [];
  if (!cs.length) {
    linkSay('评估出错：引擎未返回结果，正在重试…', 'Eval error: no result from engine...', '');
    return;
  }

  if (linkBoardFp(bd) !== linkBoardFp(G.board)) {
    LINK_EVAL_PENDING = linkBoardFp(G.board);
    return;
  }
  var c0 = cs[0];
  var best = r.best || [c0.x, c0.y];
  if (!(best && best.length === 2 && best[0] >= 0 && best[1] >= 0 &&
        best[0] < N && best[1] < N && !bd[best[1]][best[0]])) {
    best = null;
    for (var i = 0; i < cs.length; i++) {
      if (cs[i] && cs[i].x >= 0 && cs[i].y >= 0 && cs[i].x < N && cs[i].y < N &&
          !bd[cs[i].y][cs[i].x]) { best = [cs[i].x, cs[i].y]; break; }
    }
    if (!best) return;
  }
  var ev = evalNum(c0.eval);
  LINK_EVAL_LAST = c0.eval || '';

  pushCurve(G.moves.length, isNaN(ev) ? 0 : ev, side === 1);
  var bc = coordName(best[0], best[1]);
  if (canDrop && isAiColor(side) && S.linkAuto && !G.over) {
    linkDropCell(bd, best[0], best[1], false);
    linkSay('评估完成，自动落子（' + (side === 1 ? '黑' : '白') + '）→ ' + bc.toUpperCase(),
            'Evaluated - auto dropping (' + (side === 1 ? 'B' : 'W') + ') at ' + bc.toUpperCase(), bc);
  } else {
    linkSay('评估完成，等待对方落子…（推荐 ' + bc.toUpperCase() + '）',
            'Evaluated - waiting for opponent (best ' + bc.toUpperCase() + ')', bc);
  }
}

function noteEngineDown() {
  G.engineOffline = true;
  LocalAI.boot();
  scheduleEngineRetry();
  refreshUI();
}

function scheduleEngineRetry() {
  if (G.retryTimer || !G.engineOffline) return;
  if ((G.retryLeft = (G.retryLeft == null ? 60 : G.retryLeft - 1)) <= 0) return;
  G.retryTimer = setTimeout(function () {
    G.retryTimer = 0;
    if (!G.engineOffline || RV_MODE || G.review) return;
    if (G.sideSettle) return;
    if (S.mode !== 'pve' || S.paused || G.over) { G.retryLeft = null; return; }
    if (isAiColor(curColor())) aiMove();
    else if (S.coach) refreshCoach();
    else scheduleEngineRetry();
  }, 2500);
}

// ---- global font preferences ----------------------------------------------------------------
// Maximising should not enlarge fonts and sections; added a Font page in Settings (user request):
// the old fitFont() computed 12-20 px from window size, enlarging the whole UI 1.5x on maximise. The root font size is now fixed,
// decided only by the Font Size three tiers; the board still scales to available area, cards / fonts no longer grow with the window.
var FONT_LEVEL_PX = { small: 12.5, normal: 13.5, large: 14.8 };
var FONT_NUM_SCALE = { small: 0.38, normal: 0.43, large: 0.50 };
var FONT_UI_DEFAULT = '"Source Han Sans SC","Source Han Sans CN","Noto Sans SC","思源黑体","PingFang SC","Hiragino Sans GB","Microsoft YaHei",system-ui,-apple-system,"Segoe UI",sans-serif';
var FONT_NUM_DEFAULT = '"Source Han Serif SC","Noto Serif SC","Noto Serif CJK SC","思源宋体","SimSun",serif';
// Weight / italic / stone style (realistic = radial-gradient highlight, flat = the system's original solid-colour stones)
var FONT_WEIGHTS = [300, 400, 500, 700, 900];
var FONT_WEIGHT_DEFAULT = 400;
var FONT_NUM_WEIGHT_DEFAULT = 700;   // Consistent with the 5-tier slider: legacy 600 normalises to Bold 700
var STONE_STYLE_DEFAULT = 'real';
// Stone 'Flat' selection had no effect (user report):
// the normalisation whitelist missed 'flat', so a saved flat fell back to 'real' as an illegal value,
// making Flat always render as realistic. All three legal values must be funnelled through this one place.
function stoneStyleOf(v) {
  return (v === 'flat' || v === 'jade' || v === 'real') ? v : STONE_STYLE_DEFAULT;
}

function fontWeightNum(v, dflt) {
  var n = Math.round(+v);
  // 600 was the legacy stone default; the slider has only 5 tiers (300/400/500/700/900), so the old value maps to 700.
  if (n === 600) return 700;
  return (FONT_WEIGHTS.indexOf(n) >= 0) ? n : dflt;
}
// Strip wrapping quotes from font names before saving: old builds stored "Source Han Serif SC" (with quotes) directly,
// which does not match bare names in the new list -> duplicate rows / wrong selected row.
function cleanFontName(v) {
  return String(v || '').replace(/[\\"']/g, '').trim();
}
function normalizeFontCfg(o) {
  var f = (o && typeof o === 'object') ? o : {};
  var size = (f.size === 'small' || f.size === 'large') ? f.size : 'normal';
  var numSize = (f.numSize === 'small' || f.numSize === 'large') ? f.numSize : 'normal';
  return {
    size: size,
    ui: cleanFontName(f.ui),
    uiWeight: fontWeightNum(f.uiWeight, FONT_WEIGHT_DEFAULT),
    uiItalic: !!f.uiItalic,
    log: cleanFontName(f.log),
    logWeight: fontWeightNum(f.logWeight, FONT_WEIGHT_DEFAULT),
    logItalic: !!f.logItalic,
    num: cleanFontName(f.num),
    numSize: numSize,
    numWeight: fontWeightNum(f.numWeight, FONT_NUM_WEIGHT_DEFAULT),
    numItalic: !!f.numItalic,
    stone: stoneStyleOf(f.stone)
  };
}
function fontCfg() {
  return normalizeFontCfg(S && S.uiFont);
}
function fontFamilyCss(name, fallback) {
  var n = cleanFontName(name);
  if (!n) return fallback;
  return '"' + n + '", ' + fallback;
}
function fontRootPx() {
  var f = fontCfg();
  return FONT_LEVEL_PX[f.size] || FONT_LEVEL_PX.normal;
}
// Only change root font size / CSS variables / stone draw params, do not trigger board and curve repaint: each window calls it during boot,
// then applyFontPrefs() does one full redraw once DOM and canvas are ready.
function applyFontVars() {
  var f = fontCfg();
  document.documentElement.style.fontSize = (FONT_LEVEL_PX[f.size] || FONT_LEVEL_PX.normal) + 'px';
  var uiFam = fontFamilyCss(f.ui, FONT_UI_DEFAULT);
  // Hint text did not use the selected font (user report):
  // the old code spliced 'inherit' into the font family list as if it were a family, giving 'User font', inherit - not a valid
  // font-family, so the whole declaration was discarded by the browser and hints stayed on the default font. The fallback must be a
  // real font list (using the UI font as fallback), not a CSS keyword.
  var logFam = f.log ? fontFamilyCss(f.log, FONT_UI_DEFAULT) : uiFam;
  var bs = document.body.style;
  bs.setProperty('--font', uiFam);
  bs.setProperty('--fontweight', String(f.uiWeight));
  bs.setProperty('--fontstyle', f.uiItalic ? 'italic' : 'normal');
  bs.setProperty('--logfont', logFam);
  bs.setProperty('--logweight', String(f.logWeight));
  bs.setProperty('--logstyle', f.logItalic ? 'italic' : 'normal');
  NUM_FONT = fontFamilyCss(f.num, FONT_NUM_DEFAULT);
  NUM_SCALE = FONT_NUM_SCALE[f.numSize] || FONT_NUM_SCALE.normal;
  NUM_WEIGHT = f.numWeight;
  NUM_ITALIC = !!f.numItalic;
  STONE_STYLE = stoneStyleOf(f.stone);
}
function fitFont() {
  document.documentElement.style.fontSize = fontRootPx() + 'px';
  try { applyFontVars(); } catch (eFF) {}
}
function applyFontPrefs() {
  applyFontVars();
  try { if (!SET_MODE && G.board && els.board) paint(); } catch (eF1) {}
  try { if (!SET_MODE) drawCurve(); } catch (eF2) {}
  try { if (!SET_MODE && typeof lkPaintBoard === 'function' && LK && LK.canvas) lkPaintBoard(); } catch (eF4) {}
  try { syncFontPane(); } catch (eF3) {}
}
function fontPrefSet(patch) {
  var f = fontCfg();
  for (var k in patch) if (patch.hasOwnProperty(k)) f[k] = patch[k];
  S.uiFont = f;
  try { save(); } catch (eFS) {}
  applyFontPrefs();
}

function linkSessionOn() { return !!(G && G.linkOn); }
function settingsKey() { return 'gbcalc.settings.v1'; }

function saveRuleGlobal(r) {
  try { localStorage.setItem('gbcalc.rule.v1', String(+r)); } catch (e) {}
}
function loadRuleGlobal() {
  try {
    var v = parseInt(localStorage.getItem('gbcalc.rule.v1'), 10);
    return (v === 0 || v === 1 || v === 2) ? v : null;
  } catch (e) { return null; }
}

// cores/hashMB no longer take part in the two-save cross copy: they are owned by the dedicated
// engine key, and copying them between the two S objects was the propagation path.
function GLOBAL_LOOK_KEYS() { return ['lang', 'theme', 'cssVars', 'customBase', 'rule']; }

var MIG_KEY = 'gbcalc.mig.v1';
function migFlag(name) {
  var o = null;
  try { o = JSON.parse(localStorage.getItem(MIG_KEY) || '{}'); } catch (e) { o = null; }
  if (!o || typeof o !== 'object') o = {};
  if (o[name]) return true;
  o[name] = 1;
  try { localStorage.setItem(MIG_KEY, JSON.stringify(o)); } catch (e) {}
  return false;
}

function save() {
  if (LINK_MODE) {
    try {
      var _bs = window.GB_S;
      if (_bs) {
        if (typeof _bs.bgThink === 'boolean') S.bgThink = _bs.bgThink;
        if (_bs.turnMs >= 200 && _bs.turnMs <= 300000) S.turnMs = _bs.turnMs;
      }
    } catch (eS) {}
  }
  // Align the engine fields with the dedicated key before any window writes a save, so a stale
  // window can never write an old cores/hashMB again.
  enginePrefApplyToS();
  prefsSyncFromS();
  // The link window NEVER writes the big snapshot itself: it posts its patch, the host
  // relays it as setSync and the MAIN window applies + persists it (single authority).
  // This keeps the main window's stored state untouched by a link session.
  if (LINK_MODE && HOST) {
    try {
      var pLK = setPatchNow();
      // the link window only follows the main window's look; it never owns it. Sending the
      // resolved light/dark key back would overwrite a custom / preset theme in the main window.
      ['theme', 'customBase', 'cssVars', 'boardColor', 'pageBgColor', 'customColors'].forEach(function (f) {
        delete pLK[f];
      });
      var jLK = JSON.stringify(pLK);
      if (jLK !== __linkPatchLast) { __linkPatchLast = jLK; tellHost({ type: 'settingsPatch', patch: jLK }); }
    } catch (eLK) {}
    return;
  }
  try {
    var k = settingsKey();
    localStorage.setItem(k, JSON.stringify(S));
    // the main window is the master for play state: let the settings window follow it
    if (HOST && !SET_MODE && !LINK_MODE && !RV_MODE && !VIS_MODE) {
      var pMS = setPatchNow();
      var jMS = JSON.stringify(pMS);
      if (jMS !== __mainPatchLast) {
        __mainPatchLast = jMS;
        try { tellHost({ type: 'mainSync', patch: jMS }); } catch (eMS) {}
      }
    }
    // (the old settings.v1 <-> link.v1 look-key mirror is gone: the patch channel owns sync)
  } catch (e) {}
}

var LINK_CFG_LAST = null;
// Opening the link window no longer changes the main window (user request):
// the old implementation re-read an archive, force-switched to pve, reset AI sides, re-laid out cards and repainted the whole page,
// changing the main window's board / mode / card positions. Now only maintain linkOn state and a small marker in the title:
// - do not reload S, switch mode, re-lay out cards, or repaint;
// - the main window's current position, analysis tasks and settings stay as they are;
// - only sync the rule to the linked window (whose own parameters start from the main window's current settings).
function setLinkMode(on) {
  if (!!G.linkOn === !!on) return;

  G.linkOn = !!on;
  document.body.classList.toggle('linkOn', !!on);
  try { localStorage.setItem('gbcalc.link.active', on ? '1' : '0'); } catch (e) {}

  LINK_EVAL_BUSY = false; LINK_EVAL_PENDING = ''; LINK_EVAL_LASTFP = ''; LINK_HAS_FRAME = false;

  if (on) {
    try { tellHost({ type: 'linkCfgSync', rule: +S.rule }); } catch (eLC) {}
  }
}

function linkIngest(o) {
  var tmp = [];
  (o.black || []).forEach(function (p) { if (p) tmp.push({ x: p.x, y: p.y, c: 1 }); });
  (o.white || []).forEach(function (p) { if (p) tmp.push({ x: p.x, y: p.y, c: 2 }); });
  if (!tmp.length) return false;
  var blacks = tmp.filter(function (p) { return p.c === 1; });
  var whites = tmp.filter(function (p) { return p.c === 2; });
  var mv = [], bi = 0, wi = 0;
  for (var i = 0; i < tmp.length; i++) {
    var takeB = (i % 2 === 0);
    var p = takeB ? blacks[bi++] : whites[wi++];
    if (!p) p = takeB ? whites[wi++] : blacks[bi++];
    if (!p) break;
    mv.push([p.x, p.y, p.c]);
  }

  if (S.mode !== 'pve') {
    S.mode = 'pve';
    [].forEach.call(els.seg_mode.querySelectorAll('button'), function (x) {
      x.classList.toggle('on', x.getAttribute('data-mode') === 'pve');
    });
    G.heat = []; G.nums = [];
    ++gAiGen;
    save();
  }
  openRecord({ moves: mv, src: 'link', rule: S.rule, first: 'b' });
  refreshUI(); paint();
  return true;
}

window.addEventListener('wheel', function (e) { if (e.ctrlKey) e.preventDefault(); }, { passive: false });

// Wheel over a card: an inner scroller (engine log, code textarea, PV list) eats the wheel and,
// once it reaches its end, the card dock behind it would not move - the page looked frozen while
// the pointer happened to be over the card. Pass the leftover delta up to the dock instead.
(function wheelChain() {
  function innerScroller(el) {
    for (var n = el; n && n !== document.body; n = n.parentElement) {
      if (n.nodeType !== 1) break;
      var st = getComputedStyle(n);
      if (!/(auto|scroll)/.test(st.overflowY)) continue;
      if (n.scrollHeight - n.clientHeight > 1) return n;
    }
    return null;
  }
  document.addEventListener('wheel', function (e) {
    if (e.defaultPrevented || e.ctrlKey || e.altKey || e.shiftKey) return;
    var t = e.target;
    if (!t || t.nodeType !== 1) return;
    var sc = innerScroller(t);
    if (!sc) return;
    var d = e.deltaY;
    if (!d) return;
    var atTop = sc.scrollTop <= 0;
    var atBot = sc.scrollTop + sc.clientHeight >= sc.scrollHeight - 1;
    if (d < 0 ? !atTop : !atBot) return;          // the inner scroller can still move
    var dock = sc.parentElement;
    while (dock && dock !== document.body && !(dock.classList && dock.classList.contains('dock')))
      dock = dock.parentElement;
    if (!dock || dock === sc || dock === document.body) return;
    if (dock.scrollHeight - dock.clientHeight <= 1) return;
    e.preventDefault();
    dock.scrollTop += d;
  }, { passive: false });
})();
window.addEventListener('keydown', function (e) {
  if (e.ctrlKey && (e.key === '+' || e.key === '-' || e.key === '=' || e.key === '0')) e.preventDefault();
}, false);

fitFont();

try {
  window.__gbProbe = {
    ver: function () { try { return APP_VERSION; } catch (e) { return "?"; } },
    snap: function () {
      return { cores: S.cores, hashMB: S.hashMB, turnMs: S.turnMs,
               aiB: !!S.aiB, aiW: !!S.aiW, mode: S.mode, paused: !!S.paused,
               busy: !!G.busy, moves: (G.moves || []).length, over: !!G.over };
    },
    setAi: function (b, w) {
      setAiSides(!!b, !!w); S.mode = "pve"; S.paused = false;
      save(); try { refreshUI(); } catch (e) {} return this.snap();
    },
    drop: function (x, y) { return place(x, y, false); },
    think: function () { try { aiMove(); } catch (e) {} return true; }
  };
} catch (e) {}

var GB_BOOT = SET_MODE ? bootSet
  : (LINK_MODE ? bootLink : (VIS_MODE ? bootVis
    : (RVA_MODE ? bootReviewAnalyze : (RVC_MODE ? bootRvc : (RV_MODE ? bootReview : boot)))));
if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', GB_BOOT);
} else {
  GB_BOOT();
}

// Cross-window state: the settings WebView writes gbcalc.setwin.v1, this page applies it. The
// storage event only fires in the *other* document, so there is no echo loop.
if (!SET_MODE) {
  window.addEventListener('storage', function (e) {
    if (!e || e.key !== SETKEY) return;
    try { setPatchApply(JSON.parse(e.newValue || 'null')); } catch (err) {}
  });
}

var LK = { frame: 'none', b: 0, w: 0, board: null, curve: [], canvas: null, curveCv: null,
            balMarks: null, balKind: 'bal1', best: null,
            detected: false };
var lkStOverride = 0;

function lkCfg() {
  try { return JSON.parse(localStorage.getItem('gbcalc.link.cfg') || '{}'); } catch (e) { return {}; }
}
function lkSaveCfg(c) { try { localStorage.setItem('gbcalc.link.cfg', JSON.stringify(c)); } catch (e) {} }
function lkSendCfg() {
  var c = lkCfg();
  tellHost({
    type: 'linkCfg',
    auto: !!c.auto, clicks: 1,
    aiB: c.aiB === true, aiW: c.aiW === true,
    rule: (c.rule >= 0 && c.rule <= 2) ? c.rule : 0,
    turnMs: (c.turnMs >= 200 && c.turnMs <= 300000) ? c.turnMs : 2000,
  });
}
function lkL(zh, en) { return (S.lang !== 'en') ? zh : en; }

function lkStatus() {
  var el = document.getElementById('lkStatus');
  if (!el) return;

  if (Date.now() - (lkStOverride || 0) < 3500) return;
  var t;
  if (LK.frame === 'locked')
    t = lkL('（黑：' + LK.b + '　白：' + LK.w + '）等待对方落子中……',
            '(Black: ' + LK.b + '  White: ' + LK.w + ') Waiting for opponent...');
  else if (LK.frame === 'pending')
    t = lkL('已框选 —— 点框上「识别」确认（或保持「自动 开」自动识别），成功后框变浅蓝绿',
            'Framed - click "Scan" (or keep "Auto" on); it turns teal on success');
  else

    t = lkL('请先点「框选棋盘」手动圈定对方棋盘 —— 框住后点框上的「识别」（或开「自动」自动找盘），成功框变浅蓝绿',
            'Click "Frame Board" first to select the opponent board manually - then click Scan on the frame (or turn Auto on); it turns teal once detected');
  el.textContent = t;
}

function lkFramedNow() { return LK.frame === 'locked'; }

function lkRemindFrame() {
  var el = document.getElementById('lkStatus');
  if (!el) return;
  el.innerHTML = '<b style="color:#e67e22">' + lkL(
    '还没锁定对方棋盘哦 —— 请先点「框选棋盘」手动圈定，再点框上的「识别」（或开「自动」自动找盘）；框变浅蓝绿后这些功能键才生效。',
    'Board not locked yet - click "Frame Board" to select it, then click "Scan" on the frame (or turn Auto on). These keys work once the frame turns teal.') + '</b>';
}

function linkBalanceSwap() {
  var st = document.getElementById('lkStatus');

  // Balance points work at any move number (also with auto-drop), so there is no move-count gate.
  try { if (window.GB_LINK_SWAPBAL) { window.GB_LINK_SWAPBAL(); return; } } catch (e) {}
  if (st) st.textContent = lkL(LK_BAL_TXT.none[0], LK_BAL_TXT.none[1]);
}

function linkBalanceEval() {
  var st = document.getElementById('lkStatus');

  try { if (window.GB_LINK_SWAPEVAL) { window.GB_LINK_SWAPEVAL(); return; } } catch (e) {}
  if (st) st.textContent = lkL(LK_BAL_TXT.none[0], LK_BAL_TXT.none[1]);
}

var LK_BAL_TXT = {
  swap:  ['引擎判定：此际应当换手（SWAP）——当前没有比换手更优的平衡点',
          'Engine says SWAP - no better balanced move than passing'],
  none:  ['引擎未返回平衡点（盘面可能已无可选点）', 'No balanced point returned by engine'],
  won:   ['盘面已有成五点 —— 必胜局面没有平衡可言', 'Board already has a five - no balance in a won position'],
  done1: ['平衡一手（最接近 0 分）：', 'Balanced move (closest to 0): '],
  done2: ['平衡两手：', 'Balanced pair: '],
  riffy: ['RIF 开局库评估完成 —— 以下为最平衡的 3 个点（黑≈0 / 白≈0）',
          'RIF openings evaluated - 3 most balanced points (B~0 / W~0)'],
  run:   ['平衡计算中（引擎官方平衡迭代）…', 'Balancing (engine official)...']
};

function lkSyncCount() {
  var el = document.getElementById('lkCount');
  if (!el) return;
  var n = LK.b + LK.w;
  el.textContent = lkL('共 ' + n + ' 子 · 黑 ' + LK.b + ' · 白 ' + LK.w + '',
                       'Total ' + n + ' / Black ' + LK.b + ' / White ' + LK.w + '');
}

function lkPaintBoard() {
  var cv = LK.canvas;
  if (!cv) return;
  var ctx = cv.getContext('2d');
  var cs = getComputedStyle(document.body);
  var css = function (k, dft) { var v = cs.getPropertyValue(k); return (v && v.trim()) || dft; };
  var W = cv.width, H = cv.height, N = 15;

  var R = { inner: 4 / 15, coord: 13 / 15, gap: 6 / 15, top: 8 / 15, bot: 22 / 15,
            font: 8 / 15, stone: 21 / 50, star: 2 / 15, line: 1 / 15 };
  var uw = 14 + 2 * R.coord + 2 * R.inner, uh = R.top + 14 + R.bot;
  var cell = Math.min(W / uw, H / uh);
  var ox = (W - cell * uw) / 2 + cell * (R.inner + R.coord);
  var oy = (H - cell * uh) / 2 + cell * R.top;
  var span = cell * 14, gapPx = cell * R.gap, r = cell * R.stone;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, W, H);
  ctx.fillStyle = css('--board', '#d9b878');
  ctx.fillRect(0, 0, W, H);

  ctx.strokeStyle = css('--line', '#24282c');
  // 2026-10-30: Link board grid lines at half the previous thickness; the frame keeps
  // its 2:1 ratio to the inner grid. Stone outlines below stay unchanged.
  var gridLw = Math.max(1, cell * R.line) * 0.5;
  ctx.lineWidth = gridLw;
  ctx.beginPath();
  for (var i = 0; i < N; i++) {
    var o = cell * i;
    ctx.moveTo(ox, oy + o); ctx.lineTo(ox + span, oy + o);
    ctx.moveTo(ox + o, oy); ctx.lineTo(ox + o, oy + span);
  }
  ctx.stroke();

  // Same as the main board: frame twice as thick as the inner lines.
  ctx.save();
  ctx.lineWidth = gridLw * 2;
  ctx.strokeRect(ox, oy, span, span);
  ctx.restore();

  ctx.fillStyle = css('--axis', '#3d4247');
  ctx.font = '400 ' + Math.max(6, cell * R.font) + 'px "Segoe UI",system-ui,sans-serif';
  ctx.textBaseline = 'middle';
  for (i = 0; i < N; i++) {
    var cy = oy + cell * i, cx = ox + cell * i, row = String(N - i);
    ctx.textAlign = 'right';  ctx.fillText(row, ox - gapPx, cy);
    ctx.textAlign = 'left';   ctx.fillText(row, ox + span + gapPx, cy);
    ctx.textAlign = 'center';
    ctx.fillText(String.fromCharCode(65 + i), cx, oy + span + gapPx + cell * (R.coord / 2));
  }

  ctx.fillStyle = css('--star', '#14171a');
  [3, 7, 11].forEach(function (sa) {
    [3, 7, 11].forEach(function (sb) {
      ctx.beginPath();
      ctx.arc(ox + sa * cell, oy + sb * cell, Math.max(1.2, cell * R.star), 0, Math.PI * 2);
      ctx.fill();
    });
  });

  var bd = LK.board;

  if (LK.best && LK.best.x >= 0 && LK.best.y >= 0) {
    var bpx = ox + LK.best.x * cell, bpy = oy + LK.best.y * cell, br2 = cell * 0.46;
    ctx.beginPath(); ctx.arc(bpx, bpy, br2, 0, Math.PI * 2);
    ctx.strokeStyle = 'rgba(47,216,255,.95)'; ctx.lineWidth = Math.max(2, cell * 0.09); ctx.stroke();
    ctx.beginPath(); ctx.arc(bpx, bpy, br2 * 0.8, 0, Math.PI * 2);
    ctx.strokeStyle = 'rgba(255,255,255,.55)'; ctx.lineWidth = 1; ctx.stroke();
  }

  var stoneN = 0;
  for (var y = 0; y < N; ++y) for (var x = 0; x < N; ++x) {
    var st = bd && bd[y] && bd[y][x];
    if (!st) continue;
    stoneN++;
    stoneDraw(ctx, ox + x * cell, oy + y * cell, r, st, Math.max(0.75, cell * R.line * 0.75),
              css('--blk', '#111111'), css('--blk-edge', '#e8ecf5'),
              css('--wht', '#fcfcfc'), css('--blk', '#111111'));
  }

  // The link board is rebuilt from recognition, so it has no move order: numbering it would
  // just count scan order. Off by default, opt in through LK.nums.
  if (LK.nums && bd) {
    var bn = 0, wn = 0;
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
    for (var y2 = 0; y2 < N; ++y2) for (var x2 = 0; x2 < N; ++x2) {
      var st3 = bd[y2] && bd[y2][x2];
      if (!st3) continue;
      var lnTxt = '';
      if (st3 === 1) { bn += 2; lnTxt = String(bn - 1); ctx.fillStyle = '#fff'; }
      else { wn += 2; lnTxt = String(wn); ctx.fillStyle = '#555'; }
      fitStoneNum(ctx, lnTxt, Math.max(6, cell * 0.42), r, NUM_WEIGHT);
      ctx.fillText(lnTxt, ox + x2 * cell, oy + y2 * cell);
    }
  }

  var detected = !!LK.detected || LK.frame === 'locked';
  var hint = !detected ? lkL('尚未识别到棋盘', 'No board detected yet')
           : (stoneN === 0 ? lkL('准备中…', 'Preparing…') : '');
  if (hint) {
    ctx.fillStyle = css('--sub', '#8a8a86');
    ctx.font = Math.max(10, cell * 0.85) + 'px "Segoe UI",system-ui,sans-serif';
    ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
    ctx.fillText(hint, ox + span / 2, oy + span / 2);
  }
}

function lkPaintCurve() {
  var cv = LK.curveCv;
  if (!cv) return;
  var ax = document.getElementById('lkCurveAxis'),
      scroll = document.getElementById('lkCurveScroll');
  if (!cv || !ax || !scroll) return;
  var dpr = window.devicePixelRatio || 1;
  var cs = getComputedStyle(document.body);
  var sub = (cs.getPropertyValue('--sub') || '#8a8a86').trim();
  var blk = (cs.getPropertyValue('--blk') || '#1b1916').trim();
  var bdc = (cs.getPropertyValue('--border') || '#c8c4b8').trim();
  var H = Math.round(scroll.clientHeight || 100);
  if (H < 80) H = 100;
  var padT = 6, padB = 16, y0 = padT, y1 = H - padB;
  var pts = LK.curve || [];
  var mx = 10;
  pts.forEach(function (p) { var v = Math.abs(p.b || 0); if (v > mx) mx = v; });
  var tier = 10;
  [10, 50, 150, 500, 1500].some(function (t) { tier = t; return mx <= t; });
  function yOf(v) {
    var t = (tier - v) / (2 * tier);
    return y0 + (y1 - y0) * Math.max(0, Math.min(1, t));
  }
  var steps = (tier <= 50) ? (tier / 5) : (tier / 4);
  var AXW = 34;

  ax.style.width = AXW + 'px'; ax.style.height = H + 'px';
  ax.width = Math.round(AXW * dpr); ax.height = Math.round(H * dpr);
  var ac = ax.getContext('2d');
  ac.setTransform(1, 0, 0, 1, 0, 0); ac.clearRect(0, 0, ax.width, ax.height);
  ac.scale(dpr, dpr);
  ac.font = '8px sans-serif'; ac.textBaseline = 'middle'; ac.textAlign = 'right';
  for (var g = -tier; g <= tier; g += steps) {
    var gy = yOf(g);
    ac.strokeStyle = (Math.abs(g) < 1e-9) ? sub : bdc;
    ac.lineWidth = (Math.abs(g) < 1e-9) ? 1.2 : 1;
    ac.beginPath(); ac.moveTo(AXW - 5, gy); ac.lineTo(AXW, gy); ac.stroke();
    ac.fillStyle = sub;
    ac.fillText((g > 0 ? '+' : '') + Math.round(g), AXW - 7, gy);
  }

  var availW = Math.max(140, scroll.clientWidth - 2);
  var stepX = 14, maxPly = 0;
  pts.forEach(function (p) { maxPly = Math.max(maxPly, p.i || 0); });
  var need = 12 + Math.max(0, maxPly) * stepX + 12;
  var w = Math.max(availW, need);
  cv.style.width = w + 'px'; cv.style.height = H + 'px';
  cv.width = Math.round(w * dpr); cv.height = Math.round(H * dpr);
  var ctx = cv.getContext('2d');
  ctx.setTransform(1, 0, 0, 1, 0, 0); ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.scale(dpr, dpr);
  ctx.lineWidth = 1;
  for (var g2 = -tier; g2 <= tier; g2 += steps) {
    var gy2 = yOf(g2);
    ctx.strokeStyle = (Math.abs(g2) < 1e-9) ? sub : bdc;
    ctx.lineWidth = (Math.abs(g2) < 1e-9) ? 1.2 : 1;
    ctx.beginPath(); ctx.moveTo(0, gy2); ctx.lineTo(w, gy2); ctx.stroke();
  }
  if (pts.length) {
    ctx.strokeStyle = blk;
    ctx.lineWidth = Math.max(1.3, H * 0.03);
    ctx.beginPath();
    pts.forEach(function (p, idx) {
      var px = 4 + (w - 8) * (pts.length === 1 ? 0.5 : idx / (pts.length - 1));
      var py = yOf(Math.max(-tier, Math.min(tier, p.b || 0)));
      if (idx === 0) ctx.moveTo(px, py); else ctx.lineTo(px, py);
    });
    ctx.stroke();
  }
  ctx.fillStyle = sub;
  ctx.font = '8px sans-serif';
  ctx.textAlign = 'left'; ctx.textBaseline = 'bottom';
  ctx.fillText((S.lang !== 'en') ? ('第 ' + (pts.length ? pts[pts.length - 1].i : 0) + ' 手') : ('Ply ' + (pts.length ? pts[pts.length - 1].i : 0)), 4, H - 3);
}

function bootLink() {
  try {
    // legacy key of the old link persistence line - gone (single authority: settings.v1)
    try { localStorage.removeItem('gbcalc.settings.link.v1'); } catch (eLK) {}
    // the link window STARTS from the main window's current settings: look fields AND
    // every AI parameter (cores / hash / weights / turnMs / aiB / aiW / rule ...)
    var st = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
    for (var k in st) if (S.hasOwnProperty(k)) S[k] = st[k];
    var rgLk = loadRuleGlobal();
    if (rgLk != null) S.rule = rgLk;
  } catch (e) {}
  applyFontVars();
  try { applyColors(); } catch (eLC0) {}
  document.body.setAttribute('data-theme', themeKey());
  document.body.classList.add('link');
  document.title = lkL('Link', 'Link');

  function lkBrandHTML(){

    return '<i>Meter</i> Gomoku Link';
  }
  var lkBootBrand = document.querySelector('#boot .brand');
  if (lkBootBrand) lkBootBrand.innerHTML = lkBrandHTML();

  applyFontVars();
  grab();
  var pane = document.createElement('div');
  pane.id = 'linkPane';
  pane.innerHTML =
    '<div class="lk-body">' +
      '<div class="lk-panel">' +
        '<div id="lkFnBox">' +
        '<div class="lk-sec lk-fn">' +
          '<div class="seg s3" id="lk_rule">' +
            '<button data-rule="0">' + lkL('无禁手', 'Freestyle') + '</button>' +
            '<button data-rule="1">' + lkL('长连不赢', 'Overline') + '</button>' +
            '<button data-rule="2">' + lkL('有禁手', 'Renju') + '</button>' +
          '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-btns lk-twoline">' +
          '<div class="lk-btns-row">' +
            '<button id="lk_select" class="btn">' + lkL('框选棋盘', 'Frame Board') + '</button>' +
            '<button id="lk_rcparam" class="btn" title="' +
            lkL('识别参数：把棋盘上方的按键区换成棋盘/棋子识别阈值（灰度/黑白偏差与占比、同步时间间隔），调节即时生效',
                'Recog params: swap the button area above the board for the board/stone recognition thresholds '
               + '(gray / black / white offsets and percents, interval); changes take effect live') +
            '">' + lkL('识别参数', 'Recog Params') + '</button>' +
          '</div>' +
          '<div class="lk-btns-row">' +
            '<button id="lk_real" class="btn lk-tgl" title="' +
            lkL('真实点击：鼠标会真的移到落点去按左键 —— 应对只认真实鼠标输入的程序（如 QQ 五子棋 等）。'
               + '打开期间会占用你的鼠标。',
                'Real click: the mouse really moves to the point and presses — for programs that only '
               + 'accept real mouse input (e.g. QQ Gomoku). It takes over your cursor while enabled.') +
            '">' + lkL('真实点击', 'Real Click') + '</button>' +
            '<button id="lk_auto" class="btn lk-tgl">' + lkL('自动落子', 'Auto Drop') + '</button>' +
            '<button id="lk_adcount" class="btn" title="' + lkL('落子次数：每个落点连点几下（1~3 循环）', 'Clicks per move (cycles 1-3)') + '">×1</button>' +
          '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-side">' +
          '<div class="lk-ai-row">' +
            '<span class="ai-grp">' +
              '<button id="lk_black" data-ai="b" class="tglbtn"><span class="tgl-txt">' + lkL('AI执黑', 'AI Black') + '</span></button>' +
              '<button id="lk_white" data-ai="w" class="tglbtn"><span class="tgl-txt">' + lkL('AI执白', 'AI White') + '</span></button>' +
            '</span>' +
            '<span class="ai-grp">' +
              '<span class="ai-turn">' + lkL('思考时间', 'Think Time') + '</span>' +
              '<span class="numbox ainum"><input id="lk_turn" type="number" min="0.2" max="300" step="0.1" value="2"><span class="unit">s</span></span>' +
            '</span>' +
          '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-btns">' +
          '<span class="dashed-group" id="lkSwGrp">' +
          '<span class="seg balseg lk-balseg" id="lkBalSeg">' +
          '<button id="lk_bal" class="segbtn" type="button">' + lkL('平衡点', 'Balance') + '</button>' +
          '<span class="seg-div" aria-hidden="true"></span>' +
          '<button id="lk_baln" class="segbtn seg-n" type="button">' + lkL('2 点', '2 pt') + '</button>' +
          '</span>' +
          '<button id="lk_eval" class="btn">' + lkL('交换评估', 'Swap Eval') + '</button>' +
          '<button id="lk_swxcancel" class="btn">' + lkL('取消', 'Cancel') + '</button>' +
          '</span>' +
        '</div>' +
        '</div>' +
        '<div class="lk-sec lk-fn lk-rcbox" id="lkRcBox" hidden></div>' +
        '<div class="lk-stats">' +
          '<div class="lk-stat"><span class="k">' + lkL('深度', 'Depth') + '</span><span class="v" id="lk_s_depth">-</span></div>' +
          '<div class="lk-stat"><span class="k">' + lkL('速度', 'Speed') + '</span><span class="v" id="lk_s_speed">-</span></div>' +
          '<div class="lk-stat"><span class="k">' + lkL('节点', 'Nodes') + '</span><span class="v" id="lk_s_nodes">-</span></div>' +
          '<div class="lk-stat"><span class="k">' + lkL('评估', 'Eval') + '</span><span class="v" id="lk_s_eval">-</span></div>' +
        '</div>' +
        '<div id="lkStatus" class="lk-status"></div>' +
      '</div>' +
      '<div class="lk-boardcol">' +
        '<div class="lk-count" id="lkCount"></div>' +
        '<canvas id="lkBoard" width="640" height="640"></canvas>' +
      '</div>' +
    '</div>' +
    '<div class="lk-drmask" id="lkSlotMask" hidden></div>' +
    '<div class="lk-drawer" id="lkSlotDrawer" hidden>' +
      '<div class="lk-dr-hd">' +
        '<span class="lk-dr-ttl" id="lk_slotInfo"></span>' +
        '<button id="lk_slotX" class="lk-dr-x" aria-label="close" title="' + lkL('关闭', 'Close') + '">&#215;</button>' +
      '</div>' +
      '<div class="lk-dr-frame">' +
        '<div class="lk-dr-list" id="lkSlotList"></div>' +
      '</div>' +
      '<div class="lk-dr-keys">' +
        '<button id="lk_slotPick" class="btn">' + lkL('加载', 'Load') + '</button>' +
        '<button id="lk_slotAll" class="btn">' + lkL('全选', 'All') + '</button>' +
        '<button id="lk_slotDel" class="btn">' + lkL('删除', 'Delete') + '</button>' +
        '<button id="lk_slotUndo" class="btn">' + lkL('撤销', 'Undo') + '</button>' +
      '</div>' +
    '</div>' +
    '<div class="lk-namemask" id="lkNameMask" hidden>' +
      '<div class="lk-namebox">' +
        '<div class="lk-nm-hd">' +
          '<span class="lk-nm-ttl" id="lk_nameTtl"></span>' +
          '<span class="lk-nm-keys">' +
            '<button id="lk_nameOk" class="btn"></button>' +
            '<button id="lk_nameNo" class="btn"></button>' +
          '</span>' +
        '</div>' +
        '<input id="lk_nameInp" type="text" maxlength="45" autocomplete="off">' +
      '</div>' +
    '</div>' +
    '<div class="lk-brand" id="lkBrandEl"></div>';
  document.body.appendChild(pane);
  var lkBrandEl = document.getElementById('lkBrandEl');
  if (lkBrandEl) lkBrandEl.innerHTML = lkBrandHTML();

  var c = lkCfg();
  // (4.47) AI parameters start from the main window's current settings:
  // think time (and below: AI sides). Recognition thresholds keep their own archive.
  if (S.turnMs >= 200 && S.turnMs <= 300000) c.turnMs = S.turnMs;
  c.auto = false;
  lkSaveCfg(c);
  LK.canvas = document.getElementById('lkBoard');
  LK.curveCv = document.getElementById('lkCurve');
  var q = function (id) { return document.getElementById(id); };
  var segBtns = document.querySelectorAll('#lk_rule button');
  function ruleSync() {
    [].forEach.call(segBtns, function (b) {
      b.classList.toggle('on', +b.getAttribute('data-rule') === (c.rule >= 0 && c.rule <= 2 ? c.rule : 0));
    });
  }
  c.rule = (+S.rule === 0 || +S.rule === 1 || +S.rule === 2) ? +S.rule
         : ((c.rule >= 0 && c.rule <= 2) ? +c.rule : 0);
  lkSaveCfg(c);
  ruleSync();
  q('lk_auto').classList.toggle('on', !!c.auto);

  c.aiB = !!S.aiB; c.aiW = !!S.aiW;   // (4.47) follow the main window
  if (c.aiB === true && c.aiW === true) c.aiW = false;
  q('lk_auto').onclick = function () {
    c.auto = !(c.auto === true); lkSaveCfg(c);
    q('lk_auto').classList.toggle('on', c.auto === true); lkSendCfg();
    if (c.auto === true) lkBridgeSide(c.aiB ? 0 : (c.aiW ? 1 : -1));
    lkBridgeAuto(c.auto === true);

    if (!lkFramedNow()) lkRemindFrame();
  };

  function lkSyncTgl() {
    q('lk_black').classList.toggle('on', c.aiB === true);
    q('lk_white').classList.toggle('on', c.aiW === true);
  }
  q('lk_black').onclick = function () {
    c.aiB = !(c.aiB === true);
    if (c.aiB) c.aiW = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    lkBridgeSide(c.aiB ? 0 : (c.aiW ? 1 : -1));
    if (!lkFramedNow()) lkRemindFrame();
  };
  q('lk_white').onclick = function () {
    c.aiW = !(c.aiW === true);
    if (c.aiW) c.aiB = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    lkBridgeSide(c.aiW ? 1 : (c.aiB ? 0 : -1));
    if (!lkFramedNow()) lkRemindFrame();
  };
  q('lk_select').onclick = function () { tellHost({ type: 'linkSelect' }); };

  if (!migFlag('realClickOff')) c.realClick = false;
  if (c.realClick !== true && c.realClick !== false) c.realClick = false;
  lkSaveCfg(c);
  function lkSyncReal() {
    var rc = document.getElementById('__gb_realclick');
    if (!rc) return;
    if (c.realClick === true) rc.setAttribute('data-on', '1');
    else rc.removeAttribute('data-on');
  }
  window.__lkSyncReal = lkSyncReal;
  if (q('lk_real')) {
    q('lk_real').classList.toggle('on', c.realClick === true);
    q('lk_real').onclick = function () {
      c.realClick = !(c.realClick === true);
      lkSaveCfg(c);
      q('lk_real').classList.toggle('on', c.realClick === true);
      lkSyncReal();
    };
  }
  lkSyncTgl();

  var rcState = { interval: 200, gray_offset: 50, black_offset: 96,
                  white_offset: 96, black_percent: 33, white_percent: 33 };
  if (c.linkRecog && typeof c.linkRecog === 'object') {
    for (var rk in rcState) if (typeof c.linkRecog[rk] === 'number') rcState[rk] = c.linkRecog[rk] | 0;
  }
  var RC_FIELDS = [
    { key: 'interval',      id: 'lk_rc_interval', lo: 40, hi: 2000, step: 10,
      label: lkL('同步时间间隔(ms)', 'Interval (ms)'),
      hint: lkL('调小更灵敏、更跟手，但更占 CPU', 'Smaller = faster but more CPU') },
    { key: 'gray_offset',   id: 'lk_rc_gray',     lo: 0,  hi: 255,  step: 1,
      label: lkL('灰度偏差(0-255)', 'Gray offset (0-255)'),
      hint: lkL('调大更易判成棋子，调小更严格（可能漏子）', 'Larger = easier to detect, smaller = stricter') },
    { key: 'black_offset',  id: 'lk_rc_blackoff', lo: 0,  hi: 255,  step: 1,
      label: lkL('黑色偏差(0-255)', 'Black offset (0-255)'),
      hint: lkL('黑子识别过多 → 调小；黑子漏识 → 调大', 'Too many black stones -> lower; missing -> raise') },
    { key: 'black_percent', id: 'lk_rc_blackpct', lo: 0,  hi: 100,  step: 1,
      label: lkL('黑色占比(0-100)', 'Black percent (0-100)'),
      hint: lkL('黑子识别过多 → 调小；黑子漏识 → 调大', 'Too many black stones -> lower; missing -> raise') },
    { key: 'white_offset',  id: 'lk_rc_whiteoff', lo: 0,  hi: 255,  step: 1,
      label: lkL('白色偏差(0-255)', 'White offset (0-255)'),
      hint: lkL('白子识别过多 → 调小；白子漏识 → 调大', 'Too many white stones -> lower; missing -> raise') },
    { key: 'white_percent', id: 'lk_rc_whitepct', lo: 0,  hi: 100,  step: 1,
      label: lkL('白色占比(0-100)', 'White percent (0-100)'),
      hint: lkL('白子识别过多 → 调小；白子漏识 → 调大', 'Too many white stones -> lower; missing -> raise') }
  ];
  var rcBox = q('lkRcBox'), lkFnBox = q('lkFnBox');
  if (rcBox) {
    var rcHTML = '';
    for (var ri = 0; ri < RC_FIELDS.length; ri++) {
      var rf = RC_FIELDS[ri];
      rcHTML +=
        '<div class="lk-rcitem">' +
          '<div class="lk-rcnameline">' +
            '<span class="lk-rclab">' + rf.label + '</span>' +
            '<input class="lk-rcinp" type="text" inputmode="numeric" autocomplete="off" id="' + rf.id +
            '" data-min="' + rf.lo + '" data-max="' + rf.hi + '" title="' + rf.hint + '">' +
          '</div>' +
          '<input class="lk-rcsld" type="range" id="' + rf.id + '_s" min="' + rf.lo +
          '" max="' + rf.hi + '" step="' + rf.step + '" tabindex="-1">' +
        '</div>';
    }
    rcHTML +=
      '<div class="lk-rcbtns">' +
        '<button id="lk_rcGeneral" class="btn" title="' +
        lkL('通用：载入识别默认值（interval 200 / 灰度 50 / 黑偏差 96 / 黑占比 33 / 白偏差 96 / 白占比 33），可识别绝大部分棋盘',
            'General: load the recognition defaults (interval 200 / gray 50 / blackOff 96 / blackPct 33 / whiteOff 96 / whitePct 33)') +
        '">' + lkL('通用', 'General') + '</button>' +
        '<span class="lk-slotbox">' +
          '<button id="lk_rcSlotSave" class="btn" title="' +
          lkL('存档：把当前这 6 项参数按主题名称存起来（最多 50 个）',
              'Save: store the current 6 params under a theme name (max 50)') + '">' +
          lkL('存档', 'Save') + '</button>' +
          '<button id="lk_rcSlotLoad" class="btn" title="' +
          lkL('读档：展开抽屉，载入之前存档的参数', 'Load: open the drawer and load a saved preset') + '">' +
          lkL('读档', 'Load') + '</button>' +
        '</span>' +
        '<span class="lk-rcbtns-r">' +
          '<button id="lk_rcApply" class="btn">' + lkL('应用', 'Apply') + '</button>' +
          '<button id="lk_rcCancel" class="btn">' + lkL('取消', 'Cancel') + '</button>' +
        '</span>' +
      '</div>';
    rcBox.innerHTML = rcHTML;
  }
  function rcSnapshot() {
    return { interval: rcState.interval, gray_offset: rcState.gray_offset,
             black_offset: rcState.black_offset, white_offset: rcState.white_offset,
             black_percent: rcState.black_percent, white_percent: rcState.white_percent };
  }
  function rcPaint() {
    for (var pi = 0; pi < RC_FIELDS.length; pi++) {
      var pf = RC_FIELDS[pi], pv = String(rcState[pf.key]);
      var ps = q(pf.id + '_s'), pt = q(pf.id);
      if (ps) ps.value = pv;
      if (pt) pt.value = pv;
    }
  }
  var rcTimer = 0, rcOrig = null, rcOrigApplied = null;
  function rcLive() {
    clearTimeout(rcTimer);
    rcTimer = setTimeout(function () {
      tellHost({ type: 'linkRecogPreview', recog: rcSnapshot() });
    }, 120);
  }
  var rcStats = document.querySelector('#linkPane .lk-stats');
  var rcStatusSaved = null;
  var rcStatusH = 0;
  function rcPanelExtra(hide) {
    if (rcStats) rcStats.hidden = !!hide;
    var paneEl = document.getElementById('linkPane');
    if (paneEl) paneEl.classList.toggle('rcmode', !!hide);
    var st = q('lkStatus');
    if (!st) return;
    if (hide) {
      if (rcStatusSaved === null) {
        rcStatusSaved = st.innerHTML;
        if (rcStatusH > 0) { st.style.height = rcStatusH + 'px'; st.style.overflowY = 'auto'; }
      }
      var html = '';
      for (var hi = 0; hi < RC_FIELDS.length; hi++) {
        html += '<div>' + RC_FIELDS[hi].label + '：' + RC_FIELDS[hi].hint + '</div>';
      }
      st.innerHTML = html;
      st.scrollTop = 0;
    } else {
      st.style.height = '';
      st.style.overflowY = '';
      rcStatusH = 0;
      if (rcStatusSaved !== null) {
        st.innerHTML = rcStatusSaved;
        rcStatusSaved = null;
      }
    }
  }
  function rcOpen() {
    rcOrig = rcSnapshot();
    rcOrigApplied = c.linkRecog
      ? { interval: c.linkRecog.interval, gray_offset: c.linkRecog.gray_offset,
          black_offset: c.linkRecog.black_offset, white_offset: c.linkRecog.white_offset,
          black_percent: c.linkRecog.black_percent, white_percent: c.linkRecog.white_percent }
      : rcSnapshot();
    var st0 = q('lkStatus');
    rcStatusH = (st0 && st0.offsetHeight) ? Math.round(st0.offsetHeight * 0.75) : 0;
    rcPaint();
    if (lkFnBox) lkFnBox.hidden = true;
    if (rcBox) rcBox.hidden = false;
    rcPanelExtra(true);
    rcLive();
  }
  function rcClose() {
    if (rcBox) rcBox.hidden = true;
    if (lkFnBox) lkFnBox.hidden = false;
    lkSlotClose();
    lkNameClose();
    rcPanelExtra(false);
  }
  for (var fi = 0; fi < RC_FIELDS.length; fi++) {
    (function (f) {
      var s = q(f.id + '_s'), t = q(f.id);
      if (s && t) s.addEventListener('input', function () {
        var v = parseInt(s.value, 10);
        if (isNaN(v)) return;
        rcState[f.key] = v; t.value = String(v); t.__rcPrev = v; rcLive();
      });
      if (!t) return;
      t.addEventListener('focus', function () { t.__rcPrev = rcState[f.key]; });
      t.addEventListener('input', function () {
        var v = t.value.replace(/[^0-9]/g, '');
        if (v !== t.value) t.value = v;
      });
      function rcCommit() {
        var v = parseInt(t.value, 10);
        var lo = +t.getAttribute('data-min'), hi = +t.getAttribute('data-max');
        if (isNaN(v) || v < lo || v > hi) {
          t.value = String(t.__rcPrev != null ? t.__rcPrev : rcState[f.key]);
          return;
        }
        rcState[f.key] = v; t.value = String(v); t.__rcPrev = v;
        if (s) s.value = String(v);
        rcLive();
      }
      t.addEventListener('change', rcCommit);
      t.addEventListener('blur', rcCommit);
    })(RC_FIELDS[fi]);
  }
  if (q('lk_rcparam')) q('lk_rcparam').onclick = rcOpen;
  var RC_GENERAL = { interval: 200, gray_offset: 50, black_offset: 96,
                     white_offset: 96, black_percent: 33, white_percent: 33 };
  if (q('lk_rcGeneral')) q('lk_rcGeneral').onclick = function () {
    for (var gk in RC_GENERAL) rcState[gk] = RC_GENERAL[gk];
    rcPaint();
    rcLive();
  };
  if (q('lk_rcApply')) q('lk_rcApply').onclick = function () {
    c.linkRecog = rcSnapshot();
    lkSaveCfg(c);
    tellHost({ type: 'linkRecogCfg', recog: c.linkRecog });
    rcClose();
    var stRc = document.getElementById('lkStatus');
    if (stRc) stRc.textContent = lkL('识别参数已应用', 'Recognition params applied');
  };
  if (q('lk_rcCancel')) q('lk_rcCancel').onclick = function () {
    rcState = { interval: rcOrig.interval, gray_offset: rcOrig.gray_offset,
                black_offset: rcOrig.black_offset, white_offset: rcOrig.white_offset,
                black_percent: rcOrig.black_percent, white_percent: rcOrig.white_percent };
    rcPaint();
    tellHost({ type: 'linkRecogCancel', recog: rcOrigApplied });
    rcClose();
  };

  // ═══════════════════════════════════════════════════════════════════════════════════════
  // ═══════════════════════════════════════════════════════════════════════════════════════
  var LK_SLOTS_KEY = 'gbcalc.linkrecog.slots';
  var LK_SLOTS_MAX = 50;
  var LK_RC_KEYS = ['interval', 'gray_offset', 'black_offset',
                    'white_offset', 'black_percent', 'white_percent'];
  var lkSlots = [], lkSlotSel = {}, lkSlotUndo = [];
  var slotDrawer = q('lkSlotDrawer'), slotMask = q('lkSlotMask');
  function lkSlotsFromLocal() {
    try {
      var a = JSON.parse(localStorage.getItem(LK_SLOTS_KEY) || '[]');
      if (a && typeof a.length === 'number') return a;
    } catch (e) {}
    return [];
  }
  function lkSlotRecog(sl) {
    var r = (sl && sl.recog) || {}, o = {};
    for (var i = 0; i < LK_RC_KEYS.length; i++) {
      var k = LK_RC_KEYS[i];
      o[k] = (typeof r[k] === 'number') ? (r[k] | 0) : RC_GENERAL[k];
    }
    return o;
  }
  function lkSlotsStore() {
    if (lkSlots.length > LK_SLOTS_MAX) lkSlots = lkSlots.slice(0, LK_SLOTS_MAX);
    try { localStorage.setItem(LK_SLOTS_KEY, JSON.stringify(lkSlots)); } catch (e) {}
    tellHost({ type: 'linkRecogSlots', json: JSON.stringify(lkSlots) });
  }
  function lkEsc(s) {
    return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;')
                    .replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  }
  function lkSlotTime(ts) {
    var d = new Date(ts), p = function (v) { return (v < 10 ? '0' : '') + v; };
    return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate()) + ' ' +
           p(d.getHours()) + ':' + p(d.getMinutes());
  }
  function lkSlotSelNames() {
    var out = [];
    for (var i = 0; i < lkSlots.length; i++) if (lkSlotSel[lkSlots[i].name]) out.push(lkSlots[i].name);
    return out;
  }
  function lkSlotHas(name) {
    for (var i = 0; i < lkSlots.length; i++) if (lkSlots[i].name === name) return true;
    return false;
  }
  function lkSlotPaint() {
    var list = q('lkSlotList');
    if (!list) return;
    var sel = lkSlotSelNames();
    var html = '';
    if (!lkSlots.length) {
      html = '<div class="lk-dr-empty">' + lkL(
        '还没有存档 —— 先把参数调好，点「存档」命名保存（最多 50 个）',
        'No presets yet - tune the params, then press Save (max 50)') + '</div>';
    } else {
      for (var i = 0; i < lkSlots.length; i++) {
        var sl = lkSlots[i];
        html += '<div class="lk-dr-item' + (lkSlotSel[sl.name] ? ' on' : '') +
                '" data-name="' + lkEsc(sl.name) + '" title="' + lkEsc(sl.name) + '">' +
                  '<span class="lk-dr-ck">✓</span>' +
                  '<span class="lk-dr-nm">' + lkEsc(sl.name) + '</span>' +
                  '<span class="lk-dr-tm">' + lkEsc(sl.ts ? lkSlotTime(sl.ts) : '') + '</span>' +
                '</div>';
      }
    }
    list.innerHTML = html;
    // Click toggles the row, double click loads it. A double click fires two clicks first,
    // so a click is debounced by 190 ms and dropped when a second click arrives.
    [].forEach.call(list.querySelectorAll('.lk-dr-item'), function (it) {
      var nm = it.getAttribute('data-name'), hit = 0;
      it.onclick = function () {
        if (hit) { clearTimeout(hit); hit = 0; return; }      // second click: let dblclick win
        hit = setTimeout(function () { hit = 0; lkSlotToggle(nm); }, 190);
      };
      it.ondblclick = function (ev) {
        if (ev) ev.preventDefault();
        if (hit) { clearTimeout(hit); hit = 0; }
        lkSlotApply(nm);                                      // double click loads this save
      };
    });
    var ai = q('lk_slotAll');
    if (ai) ai.textContent = (lkSlots.length && sel.length === lkSlots.length)
      ? lkL('取消全选', 'Clear') : lkL('全选', 'All');
    var info = q('lk_slotInfo');
    if (info) info.textContent = lkL('已存档 ' + lkSlots.length + '/' + LK_SLOTS_MAX +
                                     ' 个 · 已选 ' + sel.length + ' 个',
                                     lkSlots.length + '/' + LK_SLOTS_MAX + ' saved · ' + sel.length + ' selected');
  }
  function lkSlotToggle(name) {
    if (lkSlotSel[name]) delete lkSlotSel[name];
    else lkSlotSel[name] = 1;
    lkSlotPaint();
  }
  function lkSlotOpen() { lkSlotSel = {}; lkSlotUndo = []; lkSlotPaint(); if (slotMask) slotMask.hidden = false; if (slotDrawer) slotDrawer.hidden = false; }
  function lkSlotClose() { if (slotDrawer) slotDrawer.hidden = true; if (slotMask) slotMask.hidden = true; }
  function lkSlotAll() {
    var all = lkSlots.length > 0 && lkSlotSelNames().length === lkSlots.length;
    lkSlotSel = {};
    if (!all) for (var i = 0; i < lkSlots.length; i++) lkSlotSel[lkSlots[i].name] = 1;
    lkSlotPaint();
  }
  // A name passed by the double click skips the single-selection check; the Load button
  // still needs exactly one row selected.
  function lkSlotApply(name) {
    var st = q('lkStatus'), nm = name || '';
    if (!nm) {
      var names = lkSlotSelNames();
      if (names.length !== 1) {
        if (st) st.textContent = lkL('请先选中 1 个存档，再点「加载」',
                                     'Select exactly one preset, then press Load');
        return;
      }
      nm = names[0];
    }
    var r = null;
    for (var i = 0; i < lkSlots.length; i++) if (lkSlots[i].name === nm) r = lkSlotRecog(lkSlots[i]);
    if (!r) { if (st) st.textContent = lkL('找不到这个存档', 'Preset not found'); return; }
    rcState = { interval: r.interval, gray_offset: r.gray_offset, black_offset: r.black_offset,
                white_offset: r.white_offset, black_percent: r.black_percent,
                white_percent: r.white_percent };
    rcPaint(); rcLive();                      // apply now (rcLive also hands the params to the host)
    lkSlotClose();
    if (st) st.textContent = lkL('已加载「' + nm + '」并即时生效', 'Loaded preset "' + nm + '" (live)');
  }
  function lkSlotDel() {
    var st = q('lkStatus'), names = lkSlotSelNames();
    if (!names.length) {
      if (st) st.textContent = lkL('请先选中要删除的存档', 'Select the presets to delete first');
      return;
    }
    var batch = [];
    lkSlots = lkSlots.filter(function (sl) {
      if (lkSlotSel[sl.name]) { batch.push(sl); return false; }
      return true;
    });
    lkSlotUndo.push(batch);                   // undo stack for the last delete
    lkSlotSel = {};
    lkSlotsStore(); lkSlotPaint();
    if (st) st.textContent = lkL('已删除 ' + batch.length + ' 个存档（点「撤销」可找回）',
                                 'Deleted ' + batch.length + ' preset(s) - Undo restores them');
  }
  function lkSlotUndoFn() {
    var st = q('lkStatus');
    if (!lkSlotUndo.length) { if (st) st.textContent = lkL('没有可撤销的删除', 'Nothing to undo'); return; }
    var batch = lkSlotUndo.pop(), back = 0;
    for (var i = 0; i < batch.length; i++) {
      if (!lkSlotHas(batch[i].name) && lkSlots.length < LK_SLOTS_MAX) { lkSlots.push(batch[i]); back++; }
    }
    lkSlotsStore(); lkSlotPaint();
    if (st) st.textContent = lkL('已撤销删除（恢复 ' + back + ' 个存档）', 'Undo done (' + back + ' restored)');
  }
  // Save-name dialog: fixed left-aligned title, no rename path (click selects, double
  // click loads), prefilled with the lowest free "Parameter N", capped at 20 chars for
  // CJK names and 45 for ASCII ones (input and confirm both truncate).
  var LK_NAME_CJK = /[\u2e80-\u9fff\uf900-\ufaff\uff00-\uffef\u3000-\u303f]/;
  function lkNameClip(s) {
    s = String(s == null ? '' : s);
    var lim = LK_NAME_CJK.test(s) ? 20 : 45;
    return s.length > lim ? s.slice(0, lim) : s;
  }
  function lkDefaultName() {
    for (var n = 1; n <= LK_SLOTS_MAX + 1; n++) {
      var nm = 'Parameter ' + n;
      if (!lkSlotHas(nm)) return nm;
    }
    return 'Parameter ' + (lkSlots.length + 1);
  }
  function lkNameOpen() {
    var box = q('lkNameMask'), inp = q('lk_nameInp');
    var tt = q('lk_nameTtl'), ok = q('lk_nameOk'), no = q('lk_nameNo');
    if (tt) tt.textContent = lkL('存档命名', 'Preset Name');
    if (ok) ok.textContent = lkL('确定', 'OK');
    if (no) no.textContent = lkL('取消', 'Cancel');
    if (inp) { inp.maxLength = 45; inp.value = lkDefaultName(); }
    if (box) box.hidden = false;
    setTimeout(function () { try { if (inp) { inp.focus(); inp.select(); } } catch (e) {} }, 30);
  }
  function lkNameClose() { var b = q('lkNameMask'); if (b) b.hidden = true; }
  function lkNameOk() {
    var st = q('lkStatus'), inp = q('lk_nameInp');
    var nm = lkNameClip(((inp && inp.value) || '').replace(/^\s+|\s+$/g, ''));
    if (!nm) nm = lkDefaultName();                    // empty name falls back to Parameter N
    var rec = rcSnapshot(), hit = false;
    for (var i = 0; i < lkSlots.length; i++) {
      if (lkSlots[i].name === nm) { lkSlots[i].recog = rec; lkSlots[i].ts = Date.now(); hit = true; break; }
    }
    if (!hit && lkSlots.length >= LK_SLOTS_MAX) {
      if (st) st.textContent = lkL('存档已满（最多 50 个）—— 请先删掉一些，或换个名字覆盖同名存档',
                                   'Preset list full (max 50) - delete some or overwrite a name');
      lkNameClose(); return;
    }
    if (!hit) lkSlots.unshift({ name: nm, recog: rec, ts: Date.now() });
    lkNameClose();
    lkSlotsStore();
    if (slotDrawer && !slotDrawer.hidden) lkSlotPaint();
    if (st) st.textContent = lkL('已存档「' + nm + '」（共 ' + lkSlots.length + ' 个）',
                                 'Saved preset "' + nm + '" (' + lkSlots.length + ' total)');
  }
  // Save opens the naming dialog; Load uses the selected save (no name passed).
  if (q('lk_rcSlotSave')) q('lk_rcSlotSave').onclick = function () { lkNameOpen(); };
  if (q('lk_rcSlotLoad')) q('lk_rcSlotLoad').onclick = function () {
    if (slotDrawer && !slotDrawer.hidden) lkSlotClose();
    else lkSlotOpen();
  };
  if (slotMask) slotMask.onclick = lkSlotClose;
  if (q('lk_slotPick')) q('lk_slotPick').onclick = function () { lkSlotApply(); };
  if (q('lk_slotAll')) q('lk_slotAll').onclick = lkSlotAll;
  if (q('lk_slotDel')) q('lk_slotDel').onclick = lkSlotDel;
  if (q('lk_slotUndo')) q('lk_slotUndo').onclick = lkSlotUndoFn;
  // The ✕ in the drawer header collapses the drawer, nothing else.
  if (q('lk_slotX')) q('lk_slotX').onclick = lkSlotClose;
  if (q('lk_nameOk')) q('lk_nameOk').onclick = lkNameOk;
  if (q('lk_nameNo')) q('lk_nameNo').onclick = lkNameClose;
  // The naming dialog has no ✕: confirm or cancel only.
  if (q('lkNameMask')) q('lkNameMask').onclick = function (ev) { if (ev && ev.target === this) lkNameClose(); };
  if (q('lk_nameInp')) {
    // hard cap while typing: 20 CJK / 45 ASCII chars
    q('lk_nameInp').addEventListener('input', function () {
      var v = lkNameClip(this.value);
      if (v !== this.value) this.value = v;
    });
    q('lk_nameInp').addEventListener('keydown', function (ev) {
      if (ev.key === 'Enter') { ev.preventDefault(); lkNameOk(); }
      else if (ev.key === 'Escape') { ev.preventDefault(); lkNameClose(); }
    });
  }
  lkSlots = lkSlotsFromLocal();               // local cache first, host pushes the authoritative copy once ready

  window.__lkRcOpen = rcOpen;
  window.__lkRcPaint = rcPaint;

  [].forEach.call(segBtns, function (b) {
    b.onclick = function () {
      c.rule = +b.getAttribute('data-rule'); lkSaveCfg(c); ruleSync(); lkSendCfg();
      lkBridgeRule(c.rule);
      saveRuleGlobal(c.rule);                  // Also write the global rule key so the main window starts on it.
      if (!lkFramedNow()) lkRemindFrame();
    };
  });

  q('lk_bal').onclick = function () {

    if (!lkFramedNow()) { lkRemindFrame(); return; }
    c.aiB = false; c.aiW = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    var sb = document.getElementById('__gb_swbal');
    if (sb) {

      sb.click();
    } else {
      lkBridgeSide(-1);
      if (typeof linkBalanceSwap === 'function') linkBalanceSwap();
    }
  };

  // Points (N) cycles 1 -> 2 -> 3 -> 1. The value is kept in the bridge so the balance search
  // and the auto-drop queue always agree on how many points to produce.
  if (q('lk_baln')) q('lk_baln').onclick = function () {
    var n = parseInt(localStorage.getItem('gb_bal_point_n') || '2', 10);
    if (!(n >= 1 && n <= 3)) n = 2;
    n = n % 3 + 1;
    if (typeof window.GB_LINK_SETBALN === 'function') {
      try { n = window.GB_LINK_SETBALN(n); } catch (eBn) {}
    } else {
      try { localStorage.setItem('gb_bal_point_n', String(n)); } catch (eBn2) {}
    }
    this.textContent = lkL(n + ' 点', n + ' pt');
    var st = document.getElementById('lkStatus');
    if (st) st.textContent = lkL('平衡点数已设为 ' + n, 'Balance point count set to ' + n);
  };

  q('lk_eval').onclick = function () {
    if (!lkFramedNow()) { lkRemindFrame(); return; }
    c.aiB = false; c.aiW = false;
    lkSaveCfg(c); lkSyncTgl(); lkSendCfg();
    var se = document.getElementById('__gb_sweval');
    if (se) se.click();
    else linkBalanceEval();
  };

  // Real stop / mark clearing lives in bridge.js (GB_LINK_SWAPCANCEL); this page only
  // calls it and reports the result.
  if (q('lk_swxcancel')) q('lk_swxcancel').onclick = function () {
    var ok = false;
    if (typeof window.GB_LINK_SWAPCANCEL === 'function') {
      try { window.GB_LINK_SWAPCANCEL(); ok = true; } catch (eSc) {
        try { console.warn('[link] swap cancel failed:', eSc); } catch (eSc2) {}
      }
    }
    var sc = document.getElementById('lkStatus');
    if (sc) {
      sc.textContent = ok
        ? lkL('已取消平衡计算，平衡标记与待落点已清除',
              'Balance cancelled; marks and pending moves cleared')
        : lkL('当前没有进行中的平衡计算', 'No balance calculation is running');
    }
  };

  (function lkBridgeSetup() {
    window.GB_STANDALONE = true;
    var BS = window.GB_S = (window.GB_S || {});
    BS.lang = S.lang; BS.dark = (S.theme !== 'light');
    BS.rule = (c.rule >= 0 && c.rule <= 2) ? c.rule : 0;
    BS.customTurnSec = Math.round((c.turnMs >= 200 ? c.turnMs : 2000) / 100) / 10;

    BS.turnMs = (c.turnMs >= 200 ? c.turnMs : 2000); BS.customSec = 600; BS.hashMB = 0;
    // storage events reach other windows only and wait for the next write, so a link window
    // opened later would never start pondering: read the shared key on boot.
    try {
      var _bst = JSON.parse(localStorage.getItem('gbcalc.settings.v1') || '{}');
      if (_bst && typeof _bst.bgThink === 'boolean') BS.bgThink = _bst.bgThink;
    } catch (eBT) {}
    if (typeof BS.bgThink !== 'boolean') BS.bgThink = false;
    BS.side = -1; BS.heatmap = false;
    BS.history = []; BS.candCache = []; BS.myEval = '-'; BS.rawEval = '';

    var bh = document.createElement('div');
    bh.id = '__gb_panel';
    bh.style.cssText = 'position:fixed;left:-9999px;top:0;width:1px;height:1px;overflow:hidden;';
    bh.innerHTML =
      '<canvas id="__gb_frame" width="8" height="8"></canvas>' +
      '<div id="__gb_hdr"></div><div id="__gb_body"></div><div id="__gb_bottombar"></div>' +
      '<span id="__gb_side_black"></span><span id="__gb_side_white"></span><span id="__gb_side_txt"></span>' +
      '<button id="__gb_autodrop"></button><button id="__gb_adcount"></button>' +

      '<button id="__gb_realclick"></button>' +
      '<button id="__gb_swbal"></button><select id="__gb_balpoint" class="sel"><option value="1">1</option><option value="2" selected>2</option><option value="3">3</option></select><button id="__gb_sweval"></button>' +
      '<span id="__gb_st_depth"></span><span id="__gb_st_eval"></span><span id="__gb_st_speed"></span>' +
      '<span id="__gb_st_nodes"></span><span id="__gb_st_line"></span>' +
      '<button data-rule="0"></button><button data-rule="1"></button><button data-rule="2"></button>';
    document.body.appendChild(bh);

    var lastBestKey = '';
    window.GBUI = {
      T: function (k) {
        var m = { connecting: lkL('连接引擎…', 'Connecting engine…'),
                  black: lkL('黑', 'Black'), white: lkL('白', 'White'),
                  no_board: lkL('未检测到棋盘', 'No board detected') };
        return m[k] || k;
      },
      initState: function () {
        try {
          var sv = JSON.parse(localStorage.getItem('gbcalc.assist.s') || '{}');
          for (var k in sv) {
            if (!BS.hasOwnProperty(k)) continue;

            if (k === 'lang' || k === 'dark') continue;
            // Rule is not restored from the assistant state (a stale key); the global rule key is the
            // only source, see bootLink / lkBridgeRule.
            if (k === 'rule') continue;
            BS[k] = sv[k];
          }
        } catch (e) {}
      },
      save: function () {
        try { localStorage.setItem('gbcalc.assist.s', JSON.stringify({
          side: BS.side, rule: BS.rule, customTurnSec: BS.customTurnSec,
          customSec: BS.customSec, hashMB: BS.hashMB, dark: BS.dark, lang: BS.lang })); }
        catch (e) {}
      },
      applyPreset: function () { BS.turnMs = Math.round((BS.customTurnSec || 2) * 1000);
                                 BS.matchMs = Math.round((BS.customSec || 600) * 1000); },
      setStatPanel: function (c0) {
        function put(id, v) { var el = document.getElementById(id); if (el) el.textContent = v; }
        put('lk_s_depth', c0 && c0.depth != null ? c0.depth : '-');
        put('lk_s_speed', c0 && c0.speed != null ? c0.speed : '-');
        put('lk_s_nodes', c0 && c0.nodes != null ? c0.nodes : '-');
        put('lk_s_eval', BS.myEval || '-');
      },
      drawChart: function () {
        try {
          var c0 = (BS.candCache && BS.candCache[0]) || null;
          var key = c0 ? (c0.x + ',' + c0.y) : '';
          if (key !== lastBestKey) {
            lastBestKey = key;
            LK.best = c0 ? { x: c0.x, y: c0.y } : null;
            if (typeof lkPaintBoard === 'function') lkPaintBoard();
          }
        } catch (e) {}
      },
      setN: function () {}, applyDark: function () {}, applyLang: function () {},
      applyOpacity: function () {}, applyBlur: function () {}, applyHash: function () {},
      paintHeat: function () {}, paintOpp: function () {}, paintSel: function () {},
      paintToggle: function () {},
      setStatus: function (html) {
        var el = document.getElementById('lkStatus');
        if (el) el.innerHTML = String(html == null ? '' : html);
      },
    };

    var sc = document.createElement('script');
    sc.src = 'bridge.js';
    sc.onload = function () {
      try {
        lkBridgeSide(c.aiB === true ? 0 : (c.aiW === true ? 1 : -1));
        lkBridgeAuto(c.auto === true);
        lkBridgeRule((c.rule >= 0 && c.rule <= 2) ? c.rule : 0);
        var srcAC = document.getElementById('__gb_adcount'), dstAC = document.getElementById('lk_adcount');
        if (srcAC && dstAC) {
          dstAC.textContent = srcAC.textContent;
          new MutationObserver(function () { dstAC.textContent = srcAC.textContent; })
            .observe(srcAC, { childList: true, characterData: true, subtree: true });
          dstAC.onclick = function () { srcAC.click(); };
        }

        var srcAD = document.getElementById('__gb_autodrop'), dstAD = document.getElementById('lk_auto');
        if (srcAD && dstAD) {
          var syncAD = function () {
            var raw = srcAD.getAttribute('data-ad-on');
            if (raw !== '0' && raw !== '1') return;
            var on = (raw === '1');
            dstAD.classList.toggle('on', on);

            if ((c.auto === true) !== on) { c.auto = on; lkSaveCfg(c); }
          };
          new MutationObserver(syncAD)
            .observe(srcAD, { attributes: true, attributeFilter: ['data-ad-on'] });
          syncAD();
        }
      } catch (e) {}
    };
    sc.onerror = function () {
      var el = document.getElementById('lkStatus');
      if (el) el.textContent = lkL('助手算法核心（bridge.js）加载失败', 'Failed to load bridge.js');
    };
    document.head.appendChild(sc);
  })();

  if (window.__lkSyncReal) window.__lkSyncReal();

  function lkBridgeSide(side) {
    var BS = window.GB_S;
    if (!BS) return;
    if (side === -1) {
      if (BS.side === 0 || BS.side === 1) {
        var cur = document.getElementById(BS.side === 0 ? '__gb_side_black' : '__gb_side_white');
        if (cur) cur.click();
      }
      return;
    }
    var el = document.getElementById(side === 0 ? '__gb_side_black' : '__gb_side_white');
    if (el && BS.side !== side) el.click();
  }
  function lkBridgeAuto(on) {
    var b = document.getElementById('__gb_autodrop');
    if (b && (b.getAttribute('data-ad-on') === '1') !== !!on) b.click();
  }
  function lkBridgeRule(rule) {
    var BS = window.GB_S;
    if (!BS || BS.rule === rule) return;
    BS.rule = rule;
    var b = document.querySelector('#__gb_panel [data-rule="' + rule + '"]');
    if (b) b.click();
  }
  var turnIn = q('lk_turn');
  if (turnIn) {
    turnIn.value = String((c.turnMs >= 200 && c.turnMs <= 300000) ? (c.turnMs / 1000) : 2);
    turnIn.onchange = function () {
      var v = parseFloat(turnIn.value);
      if (isNaN(v) || v < 0.2) v = 2;
      if (v > 300) v = 300;
      c.turnMs = Math.round(v * 1000); lkSaveCfg(c); lkSendCfg();

      if (window.GB_S) {
        window.GB_S.customTurnSec = Math.round(v * 100) / 100;
        window.GB_S.turnMs = Math.round(v * 1000);
      }
      // (4.47) the link window owns no archive: push the change through the patch channel
      S.turnMs = Math.round(v * 1000);
      try { save(); } catch (eS) {}
      var st2 = document.getElementById('lkStatus');
      if (st2) st2.textContent = lkL('思考时间已设为 ' + v + ' 秒', 'Think time set to ' + v + ' s');
    };
  }

  // Link window boots through bootLink, which had no panel init: .pinkey / .dash had no
  // handlers and loadLayout never ran, so a saved pin / layout stayed invisible there.
  try {
    prefsApplyToS();
    initPanels();
    applyLayout();
    wireColors();
    wireCards();
    wireAnalysis();
    try { syncPinKeys(); } catch (e1) {}
  } catch (ePanel) {}

  lkStatus(); lkSyncCount(); lkPaintBoard(); lkPaintCurve();
  bootDone();
  if (HOST) {
    window.chrome.webview.addEventListener('message', function (ev) {
      tellHostDefer = true;
      try { onLinkHostMsg(ev); } finally { tellHostDefer = false; }
    });
    window.chrome.webview.postMessage({ type: 'ready', theme: themeKey(), bg: pageBgHex(), lang: S.lang });
    lkSendCfg();
  }

  function onLinkHostMsg(ev) {
    var m = ev.data; if (!m) return;
    if (m.type === 'setSync') { try { setPatchApply(m.patch || null); } catch (eSL) {} return; }
    if (m.type === 'uiTheme') {

      if (m.lang === 'zh' || m.lang === 'en') { S.lang = m.lang; }
      if (m.theme === 'light' || m.theme === 'dark') document.body.setAttribute('data-theme', m.theme);
      if (m.cssVars !== undefined) { S.cssVars = m.cssVars || null; applyColorVars(S.cssVars); }
      var BSS = window.GB_S;
      if (BSS) { BSS.lang = S.lang; BSS.dark = (m.theme === 'dark'); }
      lkStatus(); lkSyncCount(); lkPaintBoard(); lkPaintCurve();
      var lkBe = document.getElementById('lkBrandEl'); if (lkBe) lkBe.innerHTML = lkBrandHTML();
      return;
    }
    if (m.type === 'linkState') {
      LK.frame = m.frame || LK.frame;

      if (LK.frame === 'locked') LK.detected = true;
      lkStatus();
      lkPaintBoard();
      return;
    }
    if (m.type === 'linkBoard') {
      var bd = newBoard();
      (m.black || []).forEach(function (p) { if (p && bd[p[1]]) bd[p[1]][p[0]] = 1; });
      (m.white || []).forEach(function (p) { if (p && bd[p[1]]) bd[p[1]][p[0]] = 2; });
      LK.board = bd;
      LK.b = m.b | 0; LK.w = m.w | 0;
      LK.frame = 'locked';
      LK.detected = true;
      lkPaintBoard(); lkSyncCount(); lkStatus();
      return;
    }
    if (m.type === 'linkEval' && m.curve) {
      LK.curve = m.curve;
      lkPaintCurve();
      return;
    }
    if (m.type === 'linkCfgSync') {
      // A rule pushed from the main window must also update BS.rule, or the engine keeps the
      // rule it already had.
      if (m.rule >= 0 && m.rule <= 2) {
        c.rule = m.rule; ruleSync(); lkBridgeRule(m.rule);
        saveRuleGlobal(m.rule);              // keep the global rule key in sync
      }
      return;
    }
    if (m.type === 'linkRecog' && m.recog) {
      // The host owns the recognition params: fill in on ready, and again after every apply.
      var rr = m.recog;
      if (typeof rr.interval === 'number')      rcState.interval = rr.interval | 0;
      if (typeof rr.gray_offset === 'number')   rcState.gray_offset = rr.gray_offset | 0;
      if (typeof rr.black_offset === 'number')  rcState.black_offset = rr.black_offset | 0;
      if (typeof rr.white_offset === 'number')  rcState.white_offset = rr.white_offset | 0;
      if (typeof rr.black_percent === 'number') rcState.black_percent = rr.black_percent | 0;
      if (typeof rr.white_percent === 'number') rcState.white_percent = rr.white_percent | 0;
      c.linkRecog = { interval: rcState.interval, gray_offset: rcState.gray_offset,
                      black_offset: rcState.black_offset, white_offset: rcState.white_offset,
                      black_percent: rcState.black_percent, white_percent: rcState.white_percent };
      lkSaveCfg(c);
      rcPaint();
      return;
    }
    if (m.type === 'linkRecogSlots' && typeof m.json === 'string') {
      // The host file is the authority for saves (localStorage commits late); seed it from the
      // local cache only while it is still empty.
      var arr = [];
      try { arr = JSON.parse(m.json) || []; } catch (eS) { arr = []; }
      if (!(arr && typeof arr.length === 'number')) arr = [];
      if (arr.length) lkSlots = arr.slice(0, LK_SLOTS_MAX);
      else {
        var loc = lkSlotsFromLocal();
        lkSlots = loc.slice(0, LK_SLOTS_MAX);
        if (lkSlots.length) lkSlotsStore();
      }
      if (slotDrawer && !slotDrawer.hidden) lkSlotPaint();
      return;
    }
    if (m.type === 'linkBalanceDone') {
      var st3 = document.getElementById('lkStatus');
      if (st3 && m.kind === 'bal1')
        st3.textContent = lkL(LK_BAL_TXT.riffy[0] + '  ' + (m.move || '') + '  ' + (m.ev || ''),
                              LK_BAL_TXT.riffy[1] + '  ' + (m.move || '') + '  ' + (m.ev || ''));
      else if (st3 && m.kind === 'bal2')
        st3.textContent = lkL(LK_BAL_TXT.done2[0] + ' ' + (m.move || '') + '  ' + (m.ev || ''),
                              LK_BAL_TXT.done2[1] + ' ' + (m.move || '') + '  ' + (m.ev || ''));

      lkPaintBoard();
      return;
    }
    if (m.type === 'linkBalanceRun') {
      var st4 = document.getElementById('lkStatus');
      if (st4) st4.textContent = lkL(LK_BAL_TXT.run[0], LK_BAL_TXT.run[1]);
      return;
    }
    if (m.type === 'linkStats') {
      // lk_s_eval has one source: this window's bridge (BS.myEval → GBUI.setStatPanel). The
      // eval relayed from the main window belongs to another board, and two writers made the
      // number flip sign.
      var sMap = { depth: 'lk_s_depth', speed: 'lk_s_speed', nodes: 'lk_s_nodes' };
      for (var sk in sMap) {
        var elv = document.getElementById(sMap[sk]);
        if (elv && m[sk] != null && m[sk] !== '') elv.textContent = m[sk];
      }

      if (m.st != null && m.st !== '') {
        var stEl = document.getElementById('lkStatus');
        if (stEl) stEl.textContent = m.st;
        lkStOverride = Date.now();

      }

      if (m.auto === false && c.auto === true) {
        c.auto = false; lkSaveCfg(c);
        var laEl = document.getElementById('lk_auto');
        if (laEl) laEl.classList.remove('on');
      }

      if (typeof m.best === 'string' && /^[a-o](?:[1-9]|1[0-5])$/.test(m.best.trim())) {
        var bt = m.best.trim();
        LK.best = { x: bt.charCodeAt(0) - 97, y: 15 - parseInt(bt.slice(1), 10) };
        lkPaintBoard();
      } else if (m.best === '') {
        LK.best = null;
        lkPaintBoard();
      }
      return;
    }
    if (m.type === 'autodropDone') {
      var el2 = document.getElementById('lkStatus');
      if (el2) el2.textContent = lkL('自动落子已点击 (' + m.x + ',' + m.y + ') × ' + m.count,
                                     'Dropped (' + m.x + ',' + m.y + ') x ' + m.count);
      return;
    }
  }
}
