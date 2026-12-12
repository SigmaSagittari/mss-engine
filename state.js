const boardElement = document.getElementById("board");
const cellEditor = document.getElementById("cell-editor");
const boardMessage = document.getElementById("board-message");
const analysisMessage = document.getElementById("analysis-message");
const analysisGoal = document.getElementById("analysis-goal");
const cellDetailPanel = document.getElementById("cell-detail");
const cellDetail = { panel: cellDetailPanel,
    parts: Object.fromEntries(Array.from(cellDetailPanel.querySelectorAll("[data-detail]"), element => [element.dataset.detail, element])),
    cell: -1, revision: 0, data: null };
const difficulty = document.getElementById("difficulty");
const customSettings = document.getElementById("custom-settings");
const settingsDialog = document.getElementById("settings-dialog");
const templatePrefix = document.getElementById("template-prefix");
const ltrEventLimit = document.getElementById("ltr-event-limit");
const policyNodeBudget = document.getElementById("policy-node-budget");
const shapeAlgo = document.getElementById("shape-algo");
const probabilityDisplay = document.getElementById("probability-display");
const coordinateDisplay = document.getElementById("coordinate-display");
const cellSizeSetting = document.getElementById("cell-size");
const rngSeedInput = document.getElementById("rng-seed");
const boardStringInput = document.getElementById("board-string");
const boardExportStatus = document.getElementById("board-export-status");
const importBoardStringButton = document.getElementById("import-board-string");
const bruteEnabled = document.getElementById("endgame-enabled");
const endgameCandidateLimit = document.getElementById("endgame-candidate-limit");
const endgameCheckAllMoves = document.getElementById("endgame-check-all-moves");
const endgameMultithread = document.getElementById("endgame-multithread");
const endgameMaxThreads = document.getElementById("endgame-max-threads");
const analysisSummary = document.getElementById("analysis-summary");
const searchStatus = document.getElementById("search-status");
const searchCount = document.getElementById("search-count");
const searchSpeed = document.getElementById("search-speed");
const searchDepth = document.getElementById("search-depth");
const boardCountRow = document.getElementById("board-count-row");
const boardCount = document.getElementById("board-count");
const thrpResultPanel = document.getElementById("thrp-result");
let mode = "play";
let playState = null;
let analysisState = null;
let probabilities = null;
let candidateCount = "";
let hoveredCell = -1;
let selectedCell = -1;
let analysisBrush = null;
const boardPresses = new Map();
let analysisRequestQueue = Promise.resolve();
let cachedAnalysis = null;
let probabilityUpdateQueue = Promise.resolve();
let probabilityRevision = 0;
let probabilityPending = false;
let operationBusy = false;
let thrpController = null;
const analysisButton = document.getElementById("analysis-button");
const searchWidths = ["search-root-width", "search-middle-width", "search-deep-width"].map((id) => document.getElementById(id));
function makeRandomSeed() {
    const words = new Uint32Array(4);
    crypto.getRandomValues(words);
    return { lo: (BigInt(words[0]) << 32n) | BigInt(words[1]), hi: (BigInt(words[2]) << 32n) | BigInt(words[3]) };
}

function activeState() {
    if (mode === "reviewer") return reviewer.frame;
    return mode === "play" ? playState : analysisState;
}

function boardSnapshot({ rows, cols, mines, cells }) {
    return { rows, cols, mines, cells: cells.replaceAll("*", "?") };
}

function analysisSnapshot(state) {
    return { ...boardSnapshot(state), candidates: [...(state.candidates ?? [])].join(",") };
}

let rng = makeRandomSeed();
