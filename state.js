const byId = document.getElementById.bind(document);
const boardElement = byId("board");
const cellEditor = byId("cell-editor");
const boardMessage = byId("board-message");
const analysisMessage = byId("analysis-message");
const environment = byId("environment");
const cellDetailPanel = byId("cell-detail");
const cellDetail = { panel: cellDetailPanel,
    parts: Object.fromEntries(Array.from(cellDetailPanel.querySelectorAll("[data-detail]"), element => [element.dataset.detail, element])),
    cell: -1, revision: 0, data: null };
const difficulty = byId("difficulty");
const customSettings = byId("custom-settings");
const settingsDialog = byId("settings-dialog");
const templatePrefix = byId("template-prefix");
const ltrEventLimit = byId("ltr-event-limit");
const policyNodeBudget = byId("policy-node-budget");
const shapeAlgo = byId("shape-algo");
const probabilityDisplay = byId("probability-display");
const coordinateDisplay = byId("coordinate-display");
const cellSizeSetting = byId("cell-size");
const rngSeedInput = byId("rng-seed");
const boardStringInput = byId("board-string");
const boardExportStatus = byId("board-export-status");
const importBoardStringButton = byId("import-board-string");
const bruteEnabled = byId("endgame-enabled");
const endgameCandidateLimit = byId("endgame-candidate-limit");
const endgameCheckAllMoves = byId("endgame-check-all-moves");
const endgameMultithread = byId("endgame-multithread");
const endgameMaxThreads = byId("endgame-max-threads");
const thrpResultPanel = byId("thrp-result");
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
const analysisButton = byId("analysis-button");
const searchWidths = ["search-root-width", "search-middle-width", "search-deep-width"].map((id) => byId(id));
function makeRandomSeed() {
    const words = new Uint32Array(4);
    crypto.getRandomValues(words);
    return { lo: (BigInt(words[0]) << 32n) | BigInt(words[1]), hi: (BigInt(words[2]) << 32n) | BigInt(words[3]) };
}

function openBoard(nextMode, initialProbability) {
    clearThrPResult();
    boardPresses.clear();
    if (mode === "reviewer") reviewer.leave();
    mode = nextMode;
    hoveredCell = -1;
    scheduleProbabilityUpdate();
    if (initialProbability !== undefined && probabilityPending)
        probabilities = Array(playState.cells.length).fill(initialProbability);
    render();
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
