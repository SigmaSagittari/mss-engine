import {byId} from "./view.js";
const value = id => byId(id).valueAsNumber;

export function riskSettings() {
    return {prefix:value("template-prefix"), eventLimit:value("ltr-event-limit")};
}

export function winConfig() {
    const {prefix,eventLimit} = riskSettings();
    const budget = value("policy-node-budget");
    const anytime = {
        rootWidth:value("search-root-width"), secondWidth:value("search-middle-width"),
        deeperWidth:value("search-deep-width"), templatePrefix:prefix,
        risk:{coarsePrefix:prefix,eventLimit}, recommendationBudget:budget < 0 ? 10000 : budget
    };
    const config = {anytime};
    if (byId("endgame-enabled").checked) config.exact = {
        layoutLimit:value("endgame-candidate-limit"),
        threads:byId("endgame-multithread").checked ? value("endgame-max-threads") : 1,
        rootMode:byId("endgame-check-all-moves").value === "all" ? "All" : "Best",
        cacheMemoryLimit:256 * 1024 * 1024
    };
    return config;
}

export function thrConfig(board, info) {
    const beginner = board.rows === 9 && board.cols === 9 && board.mines === 10;
    const prefix = beginner ? "thrp-" : "thrp-cus-";
    const exact = {
        scoring:byId("thrp-score-table").value,
        minThrP:{numerator:value(prefix+"min-percent"),denominator:100},
        individualLimit:value(prefix+"dom-limit"), jointLimit:value(prefix+"candidate-limit"),
        jointMemoryBytes:value(prefix+"root-memory-limit") * 1048576,
        queryLimit:value("thrp-query-limit")
    };
    exact.individualLimit = Math.min(exact.individualLimit,exact.jointLimit);
    const network = byId("thrp-strategy").value === "nn" && info.modelLoaded &&
        board.rows === info.modelRows && board.cols === info.modelCols;
    return network ? {exact,fallback:"Network"} : {exact,fallback:"JavaSafeEff",winRate:winConfig()};
}
