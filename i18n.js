const SearchEngine = { Safe: 1, Anytime: 3, BruteForce: 4 };
const SearchAction = { Pause: 1, Resume: 2 };
const ThrPPhase = { Enumeration: 0, Filtering: 1, Search: 2 };
const ThrPStatus = { Exact: 0, TooManyLayouts: 1, QueryLimit: 2, ProofOnly: 4, UnsupportedBoard: 5 };
const ThrPReason = { None: 0, Proved: 1, Searched: 2 };
const ThrPEngine = { None: 0, MoveProof: 1, BruteForce: 2, JavaSafeEff: 3, NN: 4 };
const ThrPAction = { Open: 1, Unflag: 2, Chord: 3 };

// 前端校验和接口失败响应共用这些编号来查找翻译提示，对应 code/ui/internal/session.h 的 Session::Error。
const ApiError = {
    TemplatePrefix: 1, // 模板数量须在 1 到目录中的模板总数之间。
    LtrEventLimit: 2, // 长期风险事件数上限须为正整数。
    BruteLimit: 3, // 暴力接管的可行摆法数阈值须为非负整数，0 表示关闭接管。
    ThreadLimit: 4, // 暴力接管的线程上限须为正整数。
    NodeLimit: 5, // 自动停止节点数须为正整数，-1 表示不限。
    SearchWidth: 6, // Anytime 第一步、第二步和后续每步的候选格数量上限须为正整数。
    BoardParameters: 7, // 行数、列数或雷数读不成整数。Eff Board 也用此码报告这三项越界。
    BoardRange: 8, // 行列数或雷数越界，或 Eff Board 缺少开出角落零格所需的安全格。
    BoardCells: 9, // 盘面串须每格一个字符，只接受 0 至 8、?、M、S、G。
    SolverOrder: 10, // 概率求解器只接受 auto 或 autoSA。
    AnalysisExpired: 11, // 请求的分析编号格式有误，或该编号的结果已不在会话中。
    CellIndex: 12, // 开局首点或查询详情的格子编号须为 0 到格数减 1 的整数。
    ThrPClicks: 14, // ThrP 的累计点击数须为非负整数。
    ThrPMissingClicks: 15, // 盘面已有揭开的格子，累计点击数却为 0。
    PlayerFlags: 16, // 旗位串须与盘面串等长，每格只接受 0 或 1。
    ThrPCandidateLimit: 17, // 根筛候选摆法上限须为正整数。
    ThrPDomLimit: 18, // 后续搜索的首次查询上限须为正整数。
    ThrPFlagOnOpen: 19, // 已揭开的格子上有旗。
    ThrPUnsolvable: 20, // 给 ThrP 的盘面没有符合所有已知条件的摆法。
    EffThreshold: 21, // Eff Board 的最低 ZNT 须为有限的正数。
    Seed: 22, // 生成盘面的种子须恰好 32 个十六进制字符，高 64 位在前。
    Minefield: 23, // 自动开格使用的实际雷位须每格用一个 0 或 1 表示。
    MineCount: 24, // 实际雷位中的雷数与盘面的总雷数不符。
    BoardMismatch: 25, // 自动开格收到与实际雷位不符的已揭数字，或收到人工指定的雷格、安全格。
    SearchTargetMine: 26, // 没有可开的确定安全格，且选中的搜索目标里有确定雷。
    SearchAction: 27, // 搜索控制只接受暂停或继续。
    UnknownEndpoint: 28, // 求解器没有提供请求的接口。
    BoardLogicConflict: 29, // 基础推理得出的格子状态、邻雷数或可行总雷数与盘面冲突。
    BoardMineCountConflict: 30, // 各连通块单独有解，整盘却凑不出指定的总雷数。
    BoardComponentConflict: 31, // 至少一个连通块没有可行摆法。
    HttpMethod: 32, // 原生 HTTP 接口要求 POST。
    RequestOrigin: 33, // 请求来源或会话令牌未通过原生服务校验。
    WorkerFailed: 34, // solver_worker.js 启动或执行求解失败时返回，异常细节见控制台。
    ThrPRootMemoryLimit: 35, // 根筛前沿表内存上限须为正整数，单位为 MiB。
    ThrPMinPercent: 36, // 最低百分比无效。
    NetworkWeights: 38,
    ThrPStrategy: 39,
    ThrPScoreTable: 37, // ThrP 的评分表选项无效。
};

const messages = {
    reviewer: ["复盘", "Reviewer", "Xem lại"],
    reviewOpen: ["导入复盘", "Open in Reviewer", "Xem lại ván này"],
    reviewBrowse: ["选择文件", "Browse files", "Chọn tệp"],
    reviewDrop: ["导入回放", "Open a replay", "Mở bản ghi"],
    reviewFormat: ["粘贴录像码，或将录像文件拖到这里。", "Paste a replay code or drop a replay file here.", "Dán mã bản ghi hoặc thả tệp bản ghi vào đây."],
    reviewWoM: ["在 Minesweeper Online 上玩？", "Playing on Minesweeper Online?", "Chơi trên Minesweeper Online?"],
    reviewWeb: ["将上方链接拖到书签栏。打开已结束的标准局回放，暂停播放后点击书签。读取完成后会自动打开复盘。", "Drag to your bookmarks bar. Pause a finished standard replay, click the bookmark and wait for the review to open.", "Kéo vào thanh dấu trang. Tạm dừng bản phát lại chuẩn đã kết thúc, nhấn dấu trang và đợi."],
    reviewLocal: ["将上方链接拖到书签栏。打开已结束的标准局回放，暂停播放后点击书签。复制录像码后，回到这里按 Ctrl + V。", "Drag to your bookmarks bar. Pause a finished standard replay, click the bookmark, wait for the copy prompt, then paste here.", "Kéo vào thanh dấu trang. Tạm dừng bản phát lại chuẩn đã kết thúc, nhấn dấu trang, đợi sao chép rồi dán tại đây."],
    reviewCopy: ["复制录像码", "Copy replay code", "Sao chép mã"],
    reviewCopied: ["已复制", "Copied", "Đã sao chép"],
    reviewLink: ["复制复盘链接", "Copy review link", "Sao chép liên kết"],
    reviewIdle: ["盘面无变化", "No board change", "Không thay đổi"],
    reviewReplace: ["更换回放", "Change replay", "Đổi bản ghi"],
    reviewPrev: ["上一步", "Previous", "Trước"],
    reviewNext: ["下一步", "Next", "Sau"],
    reviewStart: ["播放", "Play", "Phát"],
    reviewPause: ["暂停", "Pause", "Dừng"],
    reviewOpening: ["开局", "Opening", "Khai cuộc"],
    reviewUnknown: ["未评分", "Unrated", "Chưa đánh giá"],
    reviewPending: ["分析中", "Analyzing", "Đang phân tích"],
    reviewInvalid: ["无法读取此回放", "Unable to read replay", "Không thể đọc bản ghi"],
    reviewAuto: ["自动开格", "Auto-open", "Mở tự động"],
    reviewIsland: [(before, paid, left) => `孤岛 · 最少 ${before} 击，实际 ${paid} 击，剩余 ${left} 击`, (before, paid, left) => `Island · ${before} minimum, ${paid} spent, ${left} remaining`, (before, paid, left) => `Đảo · tối thiểu ${before}, đã dùng ${paid}, còn ${left}`],
    reviewCaution: ["引擎也可能判断错误，评级仅供参考。", "The engine can make mistakes. Treat this rating as a guide.", "Động cơ có thể đánh giá sai. Xếp loại chỉ mang tính tham khảo."],
    reviewProved: ["已证明最优", "Proved optimal", "Đã chứng minh tối ưu"],
    reviewPosition: [(n, m, k, total) => `${n} / ${m} 手 · ${k} / ${total} 击`, (n, m, k, total) => `${n} / ${m} moves · ${k} / ${total} clicks`, (n, m, k, total) => `${n} / ${m} nước · ${k} / ${total} lần bấm`],
    workspace: ["工作区", "Workspace", "Không gian làm việc"],
    play: ["游玩", "Play", "Chơi"],
    analysis: ["分析", "Analysis", "Phân tích"],
    openSafe: ["开到无安全格", "Open all safe cells", "Mở hết ô an toàn"],
    efficiency: ["效率", "Efficiency", "Hiệu suất"],
    fallbackSolver: ["胜率回退", "Winrate fallback", "Dự phòng tỷ lệ thắng"],
    analysisGoal: ["求解目标", "Solver goal", "Mục tiêu giải"],
    winrate: ["胜率", "Winrate", "Tỷ lệ thắng"],
    analyzeThrP: ["分析 ThrP", "Analyze ThrP", "Phân tích ThrP"],
    stopThrP: ["结束 ThrP", "Stop ThrP", "Dừng phân tích ThrP"],
    thrpStopped: ["已结束 ThrP 分析。", "ThrP analysis stopped.", "Đã dừng phân tích ThrP."],
    newGame: ["新游戏", "New game", "Ván mới"],
    boardData: ["导入/导出", "Import / Export", "Nhập / Xuất"],
    settings: ["设置", "Settings", "Cài đặt"],
    playBoard: ["游玩盘面", "Game board", "Bàn chơi"],
    editCell: ["编辑格子", "Edit cell", "Sửa ô"],
    cellContents: ["格子内容", "Cell contents", "Nội dung ô"],
    unknown: ["未知", "Unknown", "Chưa rõ"],
    safe: ["安全", "Safe", "An toàn"],
    mine: ["雷", "Mine", "Mìn"],
    candidate: ["候选", "Candidate", "Ứng viên"],
    boardStatus: ["棋盘状态", "Board status", "Trạng thái bàn chơi"],
    elapsedTime: ["用时", "Elapsed time", "Thời gian"],
    clickCount: ["点击次数", "Clicks", "Số lượt bấm"],
    layoutCount: ["可行摆法数", "Possible layouts", "Số cách bố trí mìn hợp lệ"],
    results: ["求解结果", "Solver results", "Kết quả giải"],
    thrpRate: ["实际 / 可达", "Achieved / achievable", "Thực tế / có thể đạt"],
    thrpCompletedLayouts: ["完整求解的摆法", "Layouts in completed search", "Số cách bố trí đã tìm kiếm xong"],
    candidateMoves: ["候选招法", "Candidate moves", "Các nước đi ứng viên"],
    move: ["招法", "Move", "Nước đi"],
    thrpUnsupportedCandidates: ["ThrP 指定候选搜索最多支持 512 格。", "ThrP search for selected candidates supports up to 512 cells.", "Tìm kiếm ThrP cho ứng viên đã chọn hỗ trợ tối đa 512 ô."],
    thrpAllDistribution: ["最高 ThrP 分布（全部合法摆法）", "Best possible ThrP distribution (all legal layouts)", "Phân bố ThrP tối đa (mọi cách bố trí hợp lệ)"],
    thrpNoMove: ["没有可用首招。", "No first move available.", "Không có nước đầu khả dụng."],
    thrpCusSearching: [
        p => "正在搜索全部 " + numberText(p.rootEligible) + " 张合法摆法，首次查询 " + numberText(p.searchDomCalls) + " / " + numberText(p.domLimit) + " 次。",
        p => "Searching all " + numberText(p.rootEligible) + " legal layouts. First-time queries: " + numberText(p.searchDomCalls) + " / " + numberText(p.domLimit) + ".",
        p => "Đang tìm trên cả " + numberText(p.rootEligible) + " cách bố trí hợp lệ. Truy vấn lần đầu: " + numberText(p.searchDomCalls) + " / " + numberText(p.domLimit) + "."
    ],
    thrpDistribution: [percent => `最高 ThrP 分布（≥ ${percent}%）`, percent => `Best possible ThrP distribution (≥ ${percent}%)`, percent => "Phân bố ThrP tối đa (≥ " + percent + "%)"],
    thrpMaximum: ["最高 ThrP", "Best possible ThrP", "ThrP tối đa"],
    thrpFeasible: ["可行", "Achieved", "Đạt mục tiêu"],
    thrpExtraPrefix: ["多", "Extra clicks", "Thêm"],
    thrpExtraSuffix: ["次点击", "", "lượt bấm"],
    thrpExtraClicks: [count => `多 ${count} 次点击`, count => count === 1 ? "1 extra click" : `${count} extra clicks`, count => "Thêm " + count + " lượt bấm"],
    thrpLost: ["未获胜", "Lost", "Không thắng"],
    thrpDiscarded: ["未达标或踩雷", "Missed target or hit a mine", "Không đạt mục tiêu hoặc trúng mìn"],
    thrpUnsearched: ["未纳入已完成搜索", "Outside completed search", "Chưa tìm kiếm xong"],
    thrpLayoutCount: ["摆法数", "Layouts", "Số cách bố trí"],
    cellDetails: ["格子详情", "Cell details", "Chi tiết ô"],
    mineProbability: ["雷率", "Mine probability", "Xác suất có mìn"],
    observe: ["Observe", "Observe", "Quan sát"],
    outcome: ["结局", "Outcome", "Kết quả"],
    probability: ["概率", "Probability", "Xác suất"],
    childScore: ["子评分", "Child score", "Điểm của trạng thái con"],
    scoreHistory: ["各层评分", "Scores by depth", "Điểm theo độ sâu"],
    depth: ["层", "Depth", "Độ sâu"],
    score: ["评分", "Score", "Điểm"],
    thrpMoveIncomplete: ["未搜完", "Incomplete", "Chưa tìm xong"],
    longTermRisk: ["长期风险", "Long-term risk", "Rủi ro dài hạn"],
    riskGivenMine: ["LTR 长期风险（已知此格是雷）", "Long-term risk (given this cell is a mine)", "Rủi ro dài hạn (biết ô này có mìn)"],
    riskBody: ["命中本体死猜", "chance this cell is part of an unavoidable guess", "Buộc đoán trong mẫu chính"],
    riskRemainder: ["其余情况（未命中本体）：", "Other cases (outside the core pattern):", "Các trường hợp ngoài mẫu chính:"],
    cancel: ["取消", "Cancel", "Hủy"],
    difficulty: ["难度", "Difficulty", "Độ khó"],
    beginner: ["初级 9 × 9（10 雷）", "Beginner 9 × 9 (10 mines)", "Dễ 9 × 9 (10 mìn)"],
    intermediate: ["中级 16 × 16（40 雷）", "Intermediate 16 × 16 (40 mines)", "Trung bình 16 × 16 (40 mìn)"],
    advanced: ["高级 30 × 16（99 雷）", "Expert 30 × 16 (99 mines)", "Khó 30 × 16 (99 mìn)"],
    custom: ["自定义", "Custom", "Tùy chỉnh"],
    minimumZnt: ["Eff Board 最低 ZNT (%)", "Eff Board minimum ZNT (%)", "ZNT tối thiểu của Eff Board (%)"],
    effDom: ["精确 DOM", "Exact DOM", "DOM chính xác"],
    effZntWarning: ["ZNT 门槛过高时，符合条件的盘面可能很少。", "Few boards may meet a high ZNT threshold.", "Có thể có rất ít bàn đạt ngưỡng ZNT cao."],
    zntDistribution: ["ZNT 分布", "ZNT distribution", "Phân bố ZNT"],
    zntAverage: ["频率与筛选张数", "Frequency and screening", "Tần suất và số bàn cần lọc"],
    zntHeatmap: ["热力图", "Heatmap", "Bản đồ nhiệt"],
    zntOneIn: ["达到下限（1 in N）", "At or above (1 in N)", "Đạt ngưỡng (1 in N)"],
    zntBothHits: ["自然命中/分裂命中", "Natural / split hits", "Tự nhiên / phân nhánh"],
    zntOddsInterval: ["达到下限（1 in N · 95% 区间）","At or above (1 in N · 95% CI)","Đạt ngưỡng (1 trong N · 95%)"],
    zntEstimateNote: ["相对标准误 < 5% 时仅显示估计值", "Intervals hidden for RSE < 5%.", "Ẩn khoảng khi RSE < 5%."],
    zntBand: ["本档频率", "Frequency in band", "Tần suất trong khoảng"],
    zntError: ["相对标准误", "RSE", "RSE"],
    zntSampleSize: [
        (n, s) => "自然样本 " + formatCount(n, true) + " · 分裂样本 " + formatCount(s, true) + " ·",
        (n, s) => "Natural " + formatCount(n, true) + " · Split " + formatCount(s, true) + " ·",
        (n, s) => "Tự nhiên " + formatCount(n, true) + " · Phân nhánh " + formatCount(s, true) + " ·",
    ],
    zntHeatmapLabel: ["盘面数热力图", "Board count heatmap", "Bản đồ nhiệt số bàn"],
    zntIncludeSplit: ["计入分裂采样", "Include split samples", "Tính cả mẫu phân nhánh"],
    zntWeightedScale: ["等效盘面数（对数色阶）", "Equivalent boards (log scale)", "Số bàn tương đương (thang log)"],
    zntEquivalent: ["等效命中", "Equivalent hits", "Số lượt tương đương"],
    zntLogCount: ["盘面数（对数色阶）", "Boards (log scale)", "Số bàn (thang log)"],
    zntXAxis: ["横轴", "X axis", "Trục X"],
    zntZoomOut: ["缩小热力图", "Zoom out of heatmap", "Thu nhỏ bản đồ nhiệt"],
    zntZoomIn: ["放大热力图", "Zoom in on heatmap", "Phóng to bản đồ nhiệt"],
    customBoard: ["自定义盘面", "Custom board", "Bàn chơi tùy chỉnh"],
    rows: ["行", "Rows", "Số hàng"],
    cols: ["列", "Columns", "Số cột"],
    mines: ["雷数", "Mines", "Số mìn"],
    seedLabel: ["开局种子（选填）", "Seed (optional)", "Seed (không bắt buộc)"],
    seedTip: ["32 位十六进制数", "32 hexadecimal digits", "32 chữ số thập lục phân"],
    seedPlaceholder: ["留空随机开局", "Leave blank for a random seed", "Để trống để dùng seed ngẫu nhiên"],
    reuseSeed: ["填入本局种子", "Use current seed", "Dùng seed của ván này"],
    startGame: ["开始新局", "Start game", "Bắt đầu ván mới"],
    close: ["关闭", "Close", "Đóng"],
    visibleBoard: ["可见盘面", "Visible board", "Bàn chơi đang hiển thị"],
    exportJson: ["导出 JSON", "Export JSON", "Xuất JSON"],
    exportDavid: ["导出 davidNhill", "Export davidNhill", "Xuất davidNhill"],
    importDraft: ["导入到分析草稿", "Import into analysis draft", "Nhập vào bản nháp phân tích"],
    totalClicks: ["累计点击数（含插旗、拔旗）", "Clicks so far (including placing and removing flags)", "Tổng lượt bấm (gồm cả cắm và gỡ cờ)"],
    startAnalysis: ["开始分析", "Start analysis", "Bắt đầu phân tích"],
    settingsOptions: ["设置选项", "Settings options", "Tùy chọn cài đặt"],
    winrateSolver: ["胜率求解", "Winrate Solver", "Bộ giải tỷ lệ thắng"],
    thrpSolver: ["ThrP 求解", "ThrP Solver", "Bộ giải ThrP"],
    display: ["显示", "Display", "Hiển thị"],
    interaction: ["交互", "Interaction", "Thao tác"],
    longPressFlag: ["长按标雷", "Long-press to flag", "Nhấn giữ để cắm cờ"],
    longPressDuration: ["长按时长（毫秒）", "Long-press duration in milliseconds", "Thời gian nhấn giữ (mili giây)"],
    acknowledgements: ["致谢", "Credits", "Lời cảm ơn"],
    information: ["信息", "Info", "Thông tin"],
    buildTime: ["编译时间", "Build time", "Thời điểm biên dịch"],
    nodeBudget: ["分析到指定节点自动停止", "Stop search at node count", "Dừng tìm kiếm khi đạt số nút"],
    nodeBudgetTip: ["填 -1 表示不限节点数。", "Enter -1 for no node limit.", "Nhập -1 để không giới hạn số nút."],
    bruteForce: ["暴力接管", "Brute-force takeover", "Vét cạn"],
    enable: ["启用", "Enable", "Bật"],
    belowLayouts: ["可行摆法数小于", "Fewer possible layouts than", "Khi số cách bố trí hợp lệ ít hơn"],
    scoringScope: ["评分范围", "Moves to score", "Các nước đi cần chấm điểm"],
    bestOnly: ["仅最佳招", "Best move only", "Chỉ nước đi tốt nhất"],
    allCandidates: ["全部候选", "All candidates", "Tất cả ứng viên"],
    multithreading: ["多线程", "Multithreading", "Đa luồng"],
    threadLimit: ["线程上限", "Thread limit", "Giới hạn số luồng"],
    thrpScoring: ["评分", "Scoring", "Chấm điểm"],
    thrpStrategy: ["策略", "Strategy", "Chiến lược"],
    thrpNNHint: ["NN 仅在中级（16×16，40 雷）生效。模型仍在迭代，对非效率打法到达的局面可能表现较差。", "NN applies only to Intermediate (16×16, 40 mines). The model is still in development and may perform poorly on positions reached without playing for efficiency.", "NN chỉ áp dụng ở cấp Trung bình (16×16, 40 mìn). Mô hình đang được phát triển và có thể chơi kém ở các thế cờ đạt được bằng lối chơi không ưu tiên hiệu suất."],
    thrpNN: ["NN 中局推荐", "NN midgame recommendation", "Đề xuất trung cuộc của NN"],
    thrpNNNoMove: ["NN 没有可行候选招法。", "NN found no viable candidate moves.", "NN không tìm thấy nước đi khả thi."],
    networkScore: ["网络评分", "Network score", "Điểm mạng nơ-ron"],
    thrpScoreTable: ["评分表", "Scoring table", "Bảng chấm điểm"],
    thrpScoreExponential: ["指数表", "Exponential", "Bảng hàm mũ"],
    thrpScoreCeff: ["CEFF(TOPAZ)", "CEFF(TOPAZ)", "CEFF(TOPAZ)"],
    thrpScoreGoalEff: ["Goal Eff", "Goal Eff", "Goal Eff"],
    thrpGoalEffTip: ["优先最大化达到本组最低 ThrP 的胜局数。", "Prioritize wins that meet the active takeover’s minimum ThrP.", "Ưu tiên số ván thắng đạt mức ThrP tối thiểu của nhóm đang áp dụng."],
    thrpMinPercent: ["最低 ThrP（%）", "Minimum ThrP (%)", "ThrP tối thiểu (%)"],
    thrpBeginnerTakeover: ["初级暴力接管", "Beginner brute-force takeover", "Vét cạn cho bàn dễ"],
    thrpCusTakeover: ["CUS 暴力接管", "CUS brute-force takeover", "Vét cạn cho CUS"],
    thrpCusRule: ["适用于初级以外、最多 512 格的盘面。最低 ThrP 设为 0 时，全部合法摆法参与评分，无需根筛前沿表。", "Applies to non-beginner boards up to 512 cells. A minimum ThrP of 0 scores all legal layouts without using the root frontier table.", "Áp dụng cho bàn ngoài cấp dễ có tối đa 512 ô. Đặt ThrP tối thiểu bằng 0 để chấm điểm mọi cách bố trí hợp lệ mà không dùng bảng biên ở gốc."],
    thrpCandidateLimit: ["根筛候选摆法上限", "Root candidate layout limit", "Giới hạn số cách bố trí khi lọc ở gốc"],
    thrpRootMemoryLimit: ["根筛前沿表内存上限（MiB）", "Root frontier memory limit (MiB)", "Giới hạn bộ nhớ bảng biên khi lọc ở gốc (MiB)"],
    thrpDomLimit: ["后续搜索首次查询上限", "Search first-time query limit", "Giới hạn số truy vấn lần đầu khi tìm kiếm tiếp"],
    showProbability: ["棋盘概率", "Board probabilities", "Xác suất trên bàn chơi"],
    showCoordinates: ["棋盘坐标", "Board coordinates", "Tọa độ bàn chơi"],
    cellSize: ["格子大小", "Cell size", "Kích thước ô"],
    automatic: ["自适应", "Automatic", "Tự động"],
    anytimeWidth: ["Anytime 候选格上限", "Anytime candidate limits", "Giới hạn số ô ứng viên của Anytime"],
    firstMove: ["第一步", "First move", "Nước đầu"],
    secondMove: ["第二步", "Second move", "Nước thứ hai"],
    laterMoves: ["后续每步", "Each later move", "Mỗi nước tiếp theo"],
    fiftyFiftyRisk: ["50-50 与长期风险", "50-50 and long-term risk", "50-50 và rủi ro dài hạn"],
    templatePrefix: ["模板前缀", "Template Prefix", "Tiền tố mẫu"],
    riskEventLimit: ["事件容斥上限", "event inclusion-exclusion limit", "Giới hạn sự kiện bao hàm–loại trừ"],
    shapeSolver: ["形状求解器", "Shape solver", "Bộ giải hình dạng"],
    solverOrderTip: ["autoSA 用于人工构造的极端盘面。", "autoSA is for extreme, hand-crafted boards.", "autoSA dành cho các bàn cực đoan được tạo thủ công."],
    ackChatgpt: ["，帮我实现所有代码，编写了所有的 BUG。", ", for helping me implement all the code and writing all the BUGs.", ", giúp tôi triển khai toàn bộ mã và viết ra tất cả các BUG."],
    ackGemini: ["，打回 GPT 的所有胡说八道，使项目遵从我原本的设计。", ", for rejecting all of GPT's nonsense and keeping the project faithful to my original design.", ", bác bỏ mọi lời nói nhảm của GPT, giúp dự án tuân theo thiết kế ban đầu của tôi."],
    ackDom: ["，完成了 Zini-ThrP Algo 的最后一环，使用了很有启发式的 dp。", ", for completing the final piece of the Zini-ThrP algorithm with an insightful dynamic programming approach.", ", vì đã hoàn thiện phần cuối của thuật toán Zini-ThrP bằng một cách quy hoạch động rất gợi mở."],
    ackDavid: ["，我的几乎所有工作都基于此，给予了巨大的启发。", ", for inspiring and serving as the basis of nearly all my work.", ", vì đã truyền cảm hứng và là nền tảng cho gần như toàn bộ công việc của tôi."],

    httpFailed: [status => "请求失败（HTTP " + status + "）。", status => "Request failed (HTTP " + status + ").", status => "Yêu cầu thất bại (HTTP " + status + ")."],
    requestFailed: ["请求失败。", "Request failed.", "Yêu cầu thất bại."],
    unknownErrorCode: [code => "请求失败（错误码 " + code + "）。", code => "Request failed (error code " + code + ").", code => "Yêu cầu thất bại (mã lỗi " + code + ")."],
    thrpDisconnected: ["ThrP 分析连接已中断。", "The ThrP analysis connection was interrupted.", "Kết nối phân tích ThrP đã bị gián đoạn."],
    outdatedWasm: ["载入的 Wasm 版本过旧，请刷新页面后重新分析。", "The loaded Wasm version is outdated. Reload and try again.", "Phiên bản Wasm đang dùng đã cũ. Hãy tải lại trang rồi thử lại."],
    exactComplete: ["精确枚举已完成", "Endgame bruteforce", "Đã liệt kê chính xác xong"],
    searchComplete: ["搜索已完成", "Search complete", "Đã tìm kiếm xong"],
    nodeLimitReached: ["已达到节点上限", "Node limit reached", "Đã đạt giới hạn số nút"],
    searchPaused: ["搜索已暂停", "Search paused", "Đã tạm dừng tìm kiếm"],
    searching: ["搜索中", "Searching", "Đang tìm kiếm"],
    startingSearch: ["正在开始搜索", "Starting search", "Đang bắt đầu tìm kiếm"],
    resumeSearch: ["继续搜索", "Resume search", "Tiếp tục tìm kiếm"],
    pauseSearch: ["暂停搜索", "Pause search", "Tạm dừng tìm kiếm"],
    nodeCount: [count => count + " 节点", count => count + " nodes", count => count + " nút"],
    nodeSpeed: [count => count + " 节点/秒", count => count + " nodes/s", count => count + " nút/giây"],
    completedDepth: [depth => "完成第 " + depth + " 层", depth => "Depth " + depth + " done", depth => "Đã hoàn thành độ sâu " + depth],
    cellPosition: [cell => cell + " 格", cell => "Cell " + cell, cell => "Ô " + cell],
    mineHit: ["爆炸", "Mine", "Trúng mìn"],
    numberOutcome: [digit => "数字 " + digit, digit => "Number " + digit, digit => "Số " + digit],
    restrictionsHit: [(count, probability) => "命中 " + count + " 个限制：" + probability, (count, probability) => "Matches " + count + " restrictions: " + probability, (count, probability) => "Khớp " + count + " ràng buộc: " + probability],
    guaranteedSafe: ["确定安全", "Guaranteed safe", "Chắc chắn an toàn"],
    anytime: ["Anytime", "Anytime", "Anytime"],
    exactEnumeration: ["精确枚举", "Proved", "Liệt kê chính xác"],
    endgameBruteforce: ["精确枚举", "Endgame bruteforce", "Liệt kê chính xác"],
    safeChance: ["安全率", "Safety probability", "Xác suất an toàn"],
    currentScore: ["当前评分", "Current score", "Điểm hiện tại"],
    exactWinRate: ["精确胜率", "Win probability", "Xác suất thắng chính xác"],
    thrpBar: [
        (rate, total) => `${rate}，共 ${total} 张`,
        (rate, total) => `${rate}, ${total} layouts`,
        (rate, total) => rate + ", " + total + " cách bố trí"
    ],
    exact: ["精确", "Exact", "Chính xác"],
    moveDepth: [depth => depth + " 层", depth => "Depth " + depth, depth => "Độ sâu " + depth],
    moveScore: [(score, detail) => "评分 " + score + "%，" + detail, (score, detail) => "Score " + score + "%, " + detail, (score, detail) => "Điểm " + score + "%, " + detail],
    cellDescription: [(position, detail) => position + "，" + detail, (position, detail) => position + ", " + detail, (position, detail) => position + ", " + detail],
    recommendedOpening: ["推荐首点", "Recommended first click", "Ô nên mở đầu tiên"],
    thrpOpen: ["ThrP 推荐左键开格", "ThrP recommends opening this cell", "ThrP đề xuất mở ô này"],
    thrpChord: ["ThrP 推荐左键点数字联开", "ThrP recommends chording this number", "ThrP đề xuất mở các ô lân cận bằng ô số này"],
    thrpFlag: ["ThrP 推荐插旗", "ThrP recommends placing a flag", "ThrP đề xuất cắm cờ"],
    thrpUnflag: ["ThrP 推荐拔旗", "ThrP recommends removing the flag", "ThrP đề xuất gỡ cờ"],
    gameOver: ["本局结束", "Game over", "Kết thúc ván"],
    victory: ["已获胜", "Won", "Đã thắng"],
    analysisDraft: ["分析草稿", "Analysis draft", "Bản nháp phân tích"],
    boardDimensions: [(cols, rows, mines) => cols + " 列 × " + rows + " 行，" + mines + " 雷", (cols, rows, mines) => cols + " columns × " + rows + " rows, " + mines + (mines === 1 ? " mine" : " mines"), (cols, rows, mines) => cols + " cột × " + rows + " hàng, " + mines + " mìn"],
    remainingMines: [count => "剩余雷数　" + count, count => "Mines remaining: " + count, count => "Số mìn còn lại: " + count],
    playResultStats: [
        (outcome, seconds, stats) => `${tr(outcome)}\n时间 ${seconds} s\n${stats}`,
        (outcome, seconds, stats) => `${tr(outcome)}\nTime ${seconds} s\n${stats}`,
        (outcome, seconds, stats) => `${tr(outcome)}\nThời gian ${seconds} giây\n${stats}`
    ],
    lostMessage: ["踩到地雷，本局结束。", "You hit a mine. Game over.", "Bạn đã trúng mìn. Ván chơi kết thúc."],
    openingSafe: ["正在揭开确定安全格…", "Opening confirmed safe cells…", "Đang mở các ô chắc chắn an toàn…"],
    openedSafe: [count => "自动揭开 " + count + " 格；没有确定安全格。", count => "Opened " + count + (count === 1 ? " cell" : " cells") + ". No confirmed safe cells remain.", count => "Đã tự động mở " + count + " ô. Không còn ô nào chắc chắn an toàn."],
    positiveBruteLimit: ["暴力接管阈值必须是正整数。", "The brute-force takeover threshold must be a positive integer.", "Ngưỡng chuyển sang vét cạn phải là số nguyên dương."],
    reading: ["正在读取…", "Loading…", "Đang tải…"],
    editedBoard: ["盘面已修改。", "Board updated.", "Đã cập nhật bàn chơi."],
    thrpEnumerating: [
        p => "正在枚举候选摆法，已完成 " + numberText(p.enumerated) + " / " + numberText(p.candidateCount) + " 张",
        p => "Enumerating layouts: " + numberText(p.enumerated) + " / " + numberText(p.candidateCount),
        p => "Đang liệt kê cách bố trí: " + numberText(p.enumerated) + " / " + numberText(p.candidateCount)
    ],
    thrpRoot: [
        p => "正在筛选根部，已分析 " + numberText(p.rootAnalyzed) + " / " + numberText(p.candidateCount) + " 张。已找到 " + numberText(p.rootEligible) + " 张可达 " + p.minThrPPercent + "% 的摆法。根筛节点 " + numberText(p.rootNodes) + " 个，逐盘 DOM 调用 " + numberText(p.rootDomCalls) + " 次。",
        p => "Checking root layouts: " + numberText(p.rootAnalyzed) + " / " + numberText(p.candidateCount) + ". " + numberText(p.rootEligible) + " can reach " + p.minThrPPercent + "% ThrP. Root nodes: " + numberText(p.rootNodes) + ". Per-layout DOM calls: " + numberText(p.rootDomCalls) + ".",
        p => "Đang lọc ở gốc: " + numberText(p.rootAnalyzed) + " / " + numberText(p.candidateCount) + ". Có " + numberText(p.rootEligible) + " cách bố trí có thể đạt " + p.minThrPPercent + "% ThrP. Số nút lọc ở gốc: " + numberText(p.rootNodes) + ". Số lần gọi DOM trên từng bàn: " + numberText(p.rootDomCalls) + "."
    ],
    thrpRootNodes: [
        p => "正在联合筛选根部，已处理 " + numberText(p.rootNodes) + " 个节点。",
        p => "Checking root layouts jointly. Nodes processed: " + numberText(p.rootNodes) + ".",
        p => "Đang lọc chung ở gốc. Số nút đã xử lý: " + numberText(p.rootNodes) + "."
    ],
    thrpSearching: [
        p => "正在后续搜索，首次查询 " + numberText(p.searchDomCalls) + " / " + numberText(p.domLimit) + " 次。根部找到 " + numberText(p.rootEligible) + " 张可达 " + p.minThrPPercent + "% 的摆法。",
        p => "Searching: " + numberText(p.searchDomCalls) + " / " + numberText(p.domLimit) + " first-time queries. " + numberText(p.rootEligible) + " root layouts can reach " + p.minThrPPercent + "% ThrP.",
        p => "Đang tìm kiếm tiếp: " + numberText(p.searchDomCalls) + " / " + numberText(p.domLimit) + " truy vấn lần đầu. Có " + numberText(p.rootEligible) + " cách bố trí ở gốc có thể đạt " + p.minThrPPercent + "% ThrP."
    ],
    invalidThrPLimits: ["请在设置中填写有效的 ThrP 上限。", "Enter valid ThrP limits in Settings.", "Nhập các giới hạn ThrP hợp lệ trong Cài đặt."],
    countingLayouts: ["正在计算候选摆法数…", "Counting possible layouts…", "Đang đếm số cách bố trí hợp lệ…"],
    tooManyLayouts: [count => "有 " + formatCount(count) + " 张候选摆法，超过根筛上限。", count => formatCount(count) + " possible layouts exceed the root candidate limit.", count => formatCount(count) + " cách bố trí hợp lệ vượt giới hạn lọc ở gốc."],
    thrpJavaNoMove: ["JavaSafeEff 没有找到安全招法。", "JavaSafeEff found no safe move.", "JavaSafeEff không tìm thấy nước đi an toàn."],
    thrpSafeEff: ["Java SafeEFF 建议", "Java SafeEFF recommendation", "Đề xuất của Java SafeEFF"],
    thrpProvedTooManyLayouts: [count => "已证明首招最优。" + formatCount(count) + " 张候选摆法超过根筛上限，详情未计算。", count => "First move proved optimal. Details skipped because " + formatCount(count) + " possible layouts exceed the root candidate limit.", count => "Đã chứng minh nước đầu tối ưu. Bỏ qua chi tiết vì " + formatCount(count) + " cách bố trí hợp lệ vượt giới hạn lọc ở gốc."],
    thrpLimitReached: ["已到搜索上限。", "Search limit reached.", "Đã đạt giới hạn tìm kiếm."],
    thrpLimitNoMove: ["已到搜索上限，尚未完成任何首招。", "Search limit reached before any first move was fully evaluated.", "Đã đạt giới hạn tìm kiếm trước khi đánh giá xong bất kỳ nước đầu nào."],
    thrpProvedOptimalAtLimit: ["已证明首招最优，后续搜索已到上限。", "First move proved optimal. Search limit reached.", "Đã chứng minh nước đầu tối ưu. Tìm kiếm tiếp đã đạt giới hạn."],
    thrpProvedOptimal: ["已证明首招最优。", "Proved optimal.", "Đã chứng minh tối ưu."],
    calculateThrPDetails: ["计算详细信息", "Calculate details", "Tính chi tiết"],
    thrpBruteforcedOptimal: ["暴力搜索得出最优。", "Bruteforced optimal.", "Đã tìm được phương án tối ưu bằng vét cạn."],
    thrpBoardComplete: ["当前盘面已完成。", "This board is complete.", "Bàn chơi này đã hoàn thành."],
    thrpNoOpening: [percent => `没有可达到 ${percent}% 的首招。`, percent => `No first move can reach ${percent}% ThrP.`, percent => "Không có nước đầu nào đạt " + percent + "% ThrP."],
    thrpWork: [
        (status, nodes, dom, search, percent) => (status ? tr(status, percent) + " " : "") + "根筛节点 " + numberText(nodes) + " 个，逐盘 DOM 调用 " + numberText(dom) + " 次，后续搜索首次查询 " + numberText(search) + " 次。",
        (status, nodes, dom, search, percent) => (status ? tr(status, percent) + " " : "") + "Root nodes: " + numberText(nodes) + ". Per-layout DOM calls: " + numberText(dom) + ". First-time search queries: " + numberText(search) + ".",
        (status, nodes, dom, search, percent) => (status ? tr(status, percent) + " " : "") + "Số nút lọc ở gốc: " + numberText(nodes) + ". Số lần gọi DOM trên từng bàn: " + numberText(dom) + ". Số truy vấn lần đầu khi tìm kiếm tiếp: " + numberText(search) + "."
    ],
    noEffLimit: ["留空不限", "Leave blank for no minimum", "Để trống nếu không đặt mức tối thiểu"],
    invalidEffInput: ["请输入正数或留空。", "Enter a positive number or leave blank.", "Nhập số dương hoặc để trống."],
    poolBackground: ["后台生成盘面", "Generate in background", "Tạo bàn trong nền"],
    poolSplit: ["分裂采样（仅中级）", "Split sampling (Intermediate)", "Lấy mẫu phân nhánh (Trung cấp)"],
    poolCapacity: ["蓄水池容量（张）", "Pool capacity", "Sức chứa"],
    poolLimit: ["最大同源率 (%)", "Max. same-root rate (%)", "Tỷ lệ cùng gốc tối đa (%)"],
    poolHint: ["分裂采样使用精确 DOM 判定。满池即可开局，或在至少 10 张且同源率达标时提前开局。同源率是随机抽两张来自同一棵母树的概率。分裂结果可能偏离自然分布。", "Split sampling uses exact DOM. Play when full, or with at least 10 boards if the same-root rate is within the limit. This is the chance that two draws share a root. Sampling may differ from natural generation.", "Phân nhánh dùng DOM chính xác. Bắt đầu khi đầy hoặc có ít nhất 10 bàn và tỷ lệ cùng gốc đạt yêu cầu. Đây là xác suất hai bàn lấy ngẫu nhiên có cùng gốc. Phân bố có thể khác tự nhiên."],
    poolStock: ["蓄水池", "Pool", "Kho"],
    poolRate: ["同源率", "Same root", "Cùng gốc"],
    poolRoots: ["已尝试母树", "Roots tried", "Gốc đã thử"],
    poolMethod: ["分裂采样", "Split sampling", "Phân nhánh"],
    poolNatural: ["自然筛选", "Natural screening", "Lọc tự nhiên"],
    effProgress: [
        (attempts, dom) => "已尝试 " + numberText(attempts) + " 局 · DOM " + numberText(dom) + " 次",
        (attempts, dom) => numberText(attempts) + " tried · " + numberText(dom) + " DOM calls",
        (attempts, dom) => "Đã thử " + numberText(attempts) + " ván · " + numberText(dom) + " lần gọi DOM"
    ],
    currentVisibleBoard: ["当前可见盘面", "Current visible board", "Bàn chơi đang hiển thị"],
    pasteableDraft: ["分析草稿（可粘贴 JSON 或 davidNhill 盘面）", "Analysis draft (paste JSON or a davidNhill board)", "Bản nháp phân tích (dán bàn chơi dạng JSON hoặc davidNhill)"],
    selectedJson: ["已选中 JSON，可直接复制。", "JSON selected. Ready to copy.", "Đã chọn JSON, sẵn sàng sao chép."],
    selectedDavid: ["已选中 davidNhill 文本，可直接复制。", "davidNhill text selected. Ready to copy.", "Đã chọn văn bản davidNhill, sẵn sàng sao chép."],
    unknownBoardFormat: ["无法识别盘面格式", "Unrecognized board format", "Không nhận dạng được định dạng bàn chơi"],
    invalidDavidSize: ["davidNhill 盘面行数或宽度无效", "Invalid davidNhill board dimensions", "Kích thước bàn chơi davidNhill không hợp lệ"],
    invalidBoardLength: ["盘面数据长度无效", "Invalid board data length", "Độ dài dữ liệu bàn chơi không hợp lệ"],
    invalidCellState: ["盘面状态无效", "Invalid cell state", "Trạng thái ô không hợp lệ"],
    importedBoard: ["盘面已导入到分析草稿。", "Board imported into the analysis draft.", "Đã nhập bàn chơi vào bản nháp phân tích."],
    importFailed: [error => "导入失败：" + tr(error.key, ...error.args), error => "Import failed: " + tr(error.key, ...error.args), error => "Nhập thất bại: " + tr(error.key, ...error.args)],

    // 接口或浏览器求解线程返回的错误码对应的提示。
    [ApiError.TemplatePrefix]: ["模板前缀超出目录", "The template prefix is out of range.", "Số mẫu cần dùng vượt phạm vi danh mục."],
    [ApiError.LtrEventLimit]: ["LTR 模板匹配上限必须是正整数", "The LTR template match limit must be a positive integer.", "Giới hạn số lần khớp mẫu LTR phải là số nguyên dương."],
    [ApiError.BruteLimit]: ["暴力接管阈值必须是非负整数", "The brute-force takeover threshold must be a nonnegative integer.", "Ngưỡng chuyển sang vét cạn phải là số nguyên không âm."],
    [ApiError.ThreadLimit]: ["BruteForce 核心数必须是正整数", "The brute-force thread limit must be a positive integer.", "Số luồng vét cạn phải là số nguyên dương."],
    [ApiError.NodeLimit]: ["自动停止节点数请填正整数或 -1", "Enter a positive node limit or -1.", "Nhập giới hạn số nút là số nguyên dương hoặc -1."],
    [ApiError.SearchWidth]: ["搜索候选宽度必须是正整数", "Search widths must be positive integers.", "Giới hạn số ứng viên phải là số nguyên dương."],
    [ApiError.BoardParameters]: ["盘面参数无效", "Invalid board parameters.", "Tham số bàn chơi không hợp lệ."],
    [ApiError.BoardRange]: ["自定义盘面范围无效", "Custom board dimensions or mine count are out of range.", "Kích thước bàn chơi hoặc số mìn vượt phạm vi cho phép."],
    [ApiError.BoardCells]: ["盘面数据无效", "Invalid board data.", "Dữ liệu bàn chơi không hợp lệ."],
    [ApiError.SolverOrder]: ["ShapeSolver 算法无效", "Invalid ShapeSolver algorithm.", "Thuật toán ShapeSolver không hợp lệ."],
    [ApiError.AnalysisExpired]: ["计算上下文已失效", "The analysis context has expired.", "Phiên phân tích đã hết hiệu lực."],
    [ApiError.CellIndex]: ["格子编号无效", "Invalid cell index.", "Chỉ số ô không hợp lệ."],
    [ApiError.ThrPClicks]: ["累计点击数无效", "Invalid total click count.", "Tổng lượt bấm không hợp lệ."],
    [ApiError.ThrPMissingClicks]: ["已揭开的盘面至少有一次点击", "A board with open cells needs at least one click.", "Bàn có ô đã mở phải có ít nhất một lượt bấm."],
    [ApiError.PlayerFlags]: ["玩家旗数据无效", "Invalid player flag data.", "Dữ liệu cờ của người chơi không hợp lệ."],
    [ApiError.ThrPCandidateLimit]: ["根筛候选摆法上限无效", "Invalid root candidate layout limit.", "Giới hạn số cách bố trí khi lọc ở gốc không hợp lệ."],
    [ApiError.ThrPRootMemoryLimit]: ["根筛前沿表内存上限无效", "Invalid root frontier memory limit.", "Giới hạn bộ nhớ bảng biên khi lọc ở gốc không hợp lệ."],
    [ApiError.ThrPMinPercent]: ["最低 ThrP 须为整数，初级至少为 1，CUS 至少为 0。", "Minimum ThrP must be a whole number, at least 1 for beginner or 0 for CUS.", "ThrP tối thiểu phải là số nguyên, ít nhất 1 cho cấp dễ hoặc 0 cho CUS."],
    [ApiError.NetworkWeights]: ["无法读取 NN 权重。", "Could not load the NN weights.", "Không thể tải trọng số NN."],
    [ApiError.ThrPStrategy]: ["未知的 ThrP 中局策略。", "Unknown ThrP midgame strategy.", "Chiến lược trung cuộc ThrP không xác định."],
    [ApiError.ThrPScoreTable]: ["ThrP 评分表选项无效", "Invalid ThrP scoring table.", "Bảng chấm điểm ThrP không hợp lệ."],
    [ApiError.ThrPDomLimit]: ["ThrP 后续搜索首次查询上限无效", "Invalid ThrP search first-time query limit.", "Giới hạn số truy vấn lần đầu khi tìm kiếm tiếp không hợp lệ."],
    [ApiError.ThrPFlagOnOpen]: ["已揭格上不能有玩家旗", "An open cell cannot have a player flag.", "Không thể cắm cờ trên ô đã mở."],
    [ApiError.ThrPUnsolvable]: ["ThrP 盘面无解", "This board has no solution for ThrP analysis.", "Bàn chơi này không có lời giải cho phân tích ThrP."],
    [ApiError.EffThreshold]: ["最低 ZNT 请填正数", "Enter a positive minimum ZNT.", "Nhập ZNT tối thiểu là một số dương."],
    [ApiError.Seed]: ["开局种子无效", "Invalid seed.", "Seed khởi tạo không hợp lệ."],
    [ApiError.Minefield]: ["真实雷盘数据无效", "Invalid mine layout data.", "Dữ liệu vị trí mìn không hợp lệ."],
    [ApiError.MineCount]: ["真实雷盘与总雷数不符", "The mine layout does not match the total mine count.", "Dữ liệu vị trí mìn không khớp với tổng số mìn."],
    [ApiError.BoardMismatch]: ["游玩观测与真实雷盘不符", "The visible board does not match the mine layout.", "Bàn chơi đang hiển thị không khớp với vị trí mìn thực tế."],
    [ApiError.SearchTargetMine]: ["Search 目标格已确定为雷", "The search target is a confirmed mine.", "Ô cần tìm kiếm chắc chắn có mìn."],
    [ApiError.SearchAction]: ["搜索操作无效", "Invalid search action.", "Thao tác tìm kiếm không hợp lệ."],
    [ApiError.UnknownEndpoint]: ["未知接口", "Unknown endpoint.", "Không tìm thấy điểm cuối API."],
    [ApiError.BoardLogicConflict]: ["基础逻辑冲突", "The clues contradict one another.", "Các số gợi ý mâu thuẫn nhau."],
    [ApiError.BoardMineCountConflict]: ["连通块都有解，却与雷数冲突", "The components have solutions, but their mine counts conflict with the total.", "Mỗi nhóm liên thông đều có lời giải, nhưng tổng số mìn không khớp."],
    [ApiError.BoardComponentConflict]: ["某连通块无解", "A component has no solution.", "Có một nhóm liên thông không có lời giải."],
    [ApiError.HttpMethod]: ["只接受 POST 请求", "This endpoint accepts POST requests only.", "Điểm cuối này chỉ chấp nhận yêu cầu POST."],
    [ApiError.RequestOrigin]: ["请求来源无效", "Invalid request origin.", "Nguồn yêu cầu không hợp lệ."],
    [ApiError.WorkerFailed]: ["求解器运行失败。", "The solver failed.", "Bộ giải gặp lỗi."],
};

const translatedText = new Map();
const translatedAttributes = ["aria-label", "title", "placeholder"];
const localeIndex = { "zh-CN": 0, en: 1, vi: 2 };
let locale = "en";

function tr(key, ...args) {
    const entry = messages[key][localeIndex[locale]];
    return typeof entry === "function" ? entry(...args) : entry;
}

function numberText(value, options) {
    return value.toLocaleString(locale, options);
}

function applyLanguage(language) {
    locale = language;
    document.documentElement.lang = language;
    for (const element of document.querySelectorAll("[data-i18n]"))
        element.textContent = tr(element.dataset.i18n);
    for (const attribute of translatedAttributes)
        for (const element of document.querySelectorAll("[data-i18n-" + attribute + "]"))
            element.setAttribute(attribute, tr(element.getAttribute("data-i18n-" + attribute)));
    for (const [element, [key, args]] of translatedText)
        element.textContent = tr(key, ...args);
}

class UiError extends Error {
    constructor(key, ...args) {
        super(tr(key, ...args));
        this.key = key;
        this.args = args;
    }
}

function localizedError(error) {
    if (error instanceof UiError) return error;
    console.error(error);
    return new UiError("requestFailed");
}
