const presets = {
    beginner: [9, 9, 10],
    intermediate: [16, 16, 40],
    advanced: [16, 30, 99]
};

function parseRngSeed(value) {
    if (!/^[0-9a-f]{32}$/i.test(value))
        return null;
    // 十六进制格式按高 64 位、低 64 位排列；C++ Random 初始化顺序仍为 lo、hi。
    return { hi: BigInt(`0x${value.slice(0, 16)}`), lo: BigInt(`0x${value.slice(16)}`) };
}

function formatRngSeed(seed) {
    return seed.hi.toString(16).padStart(16, "0") + seed.lo.toString(16).padStart(16, "0");
}

function neighbors(cell, state) {
    const row = Math.floor(cell / state.cols);
    const col = cell % state.cols;
    const result = [];
    for (let rowOffset = -1; rowOffset <= 1; ++rowOffset)
        for (let colOffset = -1; colOffset <= 1; ++colOffset) {
            if (rowOffset === 0 && colOffset === 0)
                continue;
            const nextRow = row + rowOffset;
            const nextCol = col + colOffset;
            if (nextRow >= 0 && nextRow < state.rows && nextCol >= 0 && nextCol < state.cols)
                result.push(nextRow * state.cols + nextCol);
        }
    return result;
}

function numberCells(minefield, state) {
    let result = "";
    for (let cell = 0; cell < minefield.length; ++cell) {
        if (minefield[cell] === "1") {
            result += "*";
            continue;
        }
        let count = 0;
        for (const neighbor of neighbors(cell, state))
            count += minefield[neighbor] === "1" ? 1 : 0;
        result += count;
    }
    return result;
}

function countThreeBV(state) {
    const { cells, numbers } = state;
    const covered = new Uint8Array(numbers.length);
    const pending = [];
    let total = 0;
    let solved = 0;
    // 每个零区计一次，零区边缘的数字格已随零区揭开。
    for (let cell = 0; cell < numbers.length; ++cell) {
        if (numbers[cell] !== "0" || covered[cell])
            continue;
        ++total;
        let complete = true;
        covered[cell] = 1;
        pending.push(cell);
        while (pending.length > 0) {
            const zero = pending.pop();
            if (cells[zero] !== "0") complete = false;
            for (const neighbor of neighbors(zero, state)) {
                if (covered[neighbor])
                    continue;
                covered[neighbor] = 1;
                if (numbers[neighbor] === "0")
                    pending.push(neighbor);
            }
        }
        if (complete) ++solved;
    }
    for (let cell = 0; cell < numbers.length; ++cell)
        if (numbers[cell] !== "*" && !covered[cell]) {
            ++total;
            if (cells[cell] === numbers[cell]) ++solved;
        }
    return { solved, total };
}

function createPlayState(rows, cols, mines, generated) {
    const state = { rows, cols, mines, cells: "?".repeat(rows * cols), playerFlags: new Set(), clicks: 0, startedAt: null, firstMove: true, lost: false, won: false, lostCell: -1 };
    if (playDifficulty === "intermediate") state.reviewSteps = [];
    if (generated) {
        state.seed = generated.seed;
        state.minefield = generated.minefield;
        state.effOpening = new Set(generated.opening);
        state.numbers = numberCells(state.minefield, state);
    }
    return state;
}

async function generate(state, first) {
    const { rows, cols, mines } = state;
    const { seed, nextSeed, minefield } = await requestApi("/api/generate-board", { rows, cols, mines, first, seed: formatRngSeed(rng) });
    return { seed, nextSeed: parseRngSeed(nextSeed), minefield, numbers: numberCells(minefield, state) };
}

function recordPlayMove(kind, cell, state = playState) {
    if (!state.reviewSteps) return;
    const { cells, playerFlags, clicks, firstMove } = state;
    const move = kind ? { kind, cell, addFlags: [], removeFlags: [] } : null;
    const steps = state.reviewSteps;
    const grade = !kind ? "reviewUnknown" : kind === ThrPAction.Unflag && !playerFlags.has(cell) ? "Blunder"
        : firstMove && kind === ThrPAction.Open ? "reviewOpening" : "reviewPending";
    const step = { cells, playerFlags: new Set(playerFlags), clicks, move, grade };
    if (kind === ThrPAction.Chord) {
        let start = steps.length;
        while (start && steps[start - 1].move?.kind === ThrPAction.Unflag) --start;
        const changes = steps.splice(start);
        if (changes.length) {
            // 只合并相邻格的净变化。重复切换保留最后一次生效的操作，其余仍逐击评价。
            const before = changes[0].playerFlags;
            const used = new Set();
            for (const next of neighbors(cell, state)) {
                if (before.has(next) === playerFlags.has(next)) continue;
                used.add(changes.findLast(change => change.move.cell === next));
            }
            // 独立操作排在合并招法之前，重建各手开始时的旗帜和累计点击数。
            const flags = new Set(before);
            let paid = changes[0].clicks;
            for (const change of changes) {
                const target = change.move.cell;
                if (used.has(change)) {
                    (playerFlags.has(target) ? move.addFlags : move.removeFlags).push(target);
                    continue;
                }
                change.playerFlags = new Set(flags);
                change.clicks = paid++;
                steps.push(change);
                if (!flags.delete(target)) flags.add(target);
            }
            step.playerFlags = flags;
            step.clicks = paid;
        }
    }
    steps.push(step);
}

function revealLocally(cell) {
    const cells = playState.cells.split("");
    playState.firstMove = false;
    const pending = [cell];
    const visited = new Set();
    while (pending.length > 0) {
        const current = pending.pop();
        if (visited.has(current) || cells[current] !== "?")
            continue;
        visited.add(current);
        if (playState.numbers[current] === "*") {
            playState.lost = true;
            playState.won = false;
            playState.lostCell = current;
            for (let index = 0; index < playState.minefield.length; ++index)
                if (playState.minefield[index] === "1")
                    cells[index] = "*";
            playState.cells = cells.join("");
            return;
        }
        cells[current] = playState.numbers[current];
        if (cells[current] === "0")
            for (const neighbor of neighbors(current, playState))
                if (cells[neighbor] === "?" && !playState.playerFlags.has(neighbor))
                    pending.push(neighbor);
    }
    playState.cells = cells.join("");
    playState.won = true;
    for (let index = 0; index < cells.length; ++index)
        if (playState.minefield[index] === "0" && cells[index] === "?") {
            playState.won = false;
            break;
        }
}

async function showPlayResult() {
    const state = playState;
    const { rows, cols, mines, minefield, clicks, won, startedAt, finishedAt } = state;
    const seconds = (finishedAt - startedAt) / 1000;
    const { solved, total } = countThreeBV(state);
    const threeBV = won ? total : `${solved} / ${total}`;
    const speed = (solved / Math.max(seconds, 0.001)).toFixed(2);
    const thrp = (100 * solved / clicks).toFixed(2);
    const stats = `3BV ${threeBV}\n3BV/s ${speed}\nCLS ${clicks}\nThrP ${thrp}%`;
    const show = (zini) => {
        let details = `${stats}\nZini ${zini > 0 ? zini : "—"}`;
        if (won) details += `\nZini/clicks ${zini > 0 ? (zini / clicks).toFixed(2) : "—"}`;
        setMessage(boardMessage, "playResultStats", won ? "success" : "error", won ? "victory" : "lostMessage", seconds.toFixed(3), details);
    };
    if (!state.ziniRequest) {
        show(null);
        state.ziniRequest = requestApi("/api/zini", { rows, cols, mines, minefield }).then(({ zini }) => zini, (error) => {
            console.error(error);
            return null;
        });
    }
    const zini = await state.ziniRequest;
    if (mode === "play" && playState === state) show(zini);
}

function finishPlayMove() {
    const finished = playState.won || playState.lost;
    if (finished) playState.finishedAt = performance.now();
    scheduleProbabilityUpdate(true);
    render();
    if (finished)
        showPlayResult();
    else
        setMessage(boardMessage, "");
}

async function revealCell(cell) {
    const startedAt = playState.startedAt ?? performance.now();
    if (!playState.minefield) {
        operationBusy = true;
        render();
        try {
            const { nextSeed, ...generated } = await generate(playState, cell);
            Object.assign(playState, generated);
            rng = nextSeed;
        } catch (error) {
            operationBusy = false;
            render();
            setErrorMessage(boardMessage, error);
            return;
        }
        operationBusy = false;
    }
    clearThrPResult();
    recordPlayMove(ThrPAction.Open, cell);
    playState = { ...playState, startedAt, clicks: playState.clicks + 1 };
    playState.playerFlags.delete(cell);
    revealLocally(cell);
    finishPlayMove();
}

function chord(cell) {
    const number = Number(playState.cells[cell]);
    const around = neighbors(cell, playState);
    const { playerFlags } = playState;
    const flagCount = around.filter((next) => playerFlags.has(next)).length;
    if (flagCount !== number)
        return;
    const targets = around.filter((next) => playState.cells[next] === "?" && !playerFlags.has(next));
    if (targets.length === 0)
        return;
    clearThrPResult();
    recordPlayMove(ThrPAction.Chord, cell);
    playState = { ...playState, clicks: playState.clicks + 1 };
    for (const target of targets) {
        if (playState.cells[target] !== "?" || playerFlags.has(target))
            continue;
        revealLocally(target);
        if (playState.lost || playState.won)
            break;
    }
    finishPlayMove();
}

function activatePlayCell(cell) {
    const value = playState.cells[cell];
    if (value === "?") {
        if (!playState.playerFlags.has(cell))
            revealCell(cell);
    } else if (value >= "1" && value <= "8")
        chord(cell);
}

function toggleFlag(cell) {
    clearThrPResult();
    const state = activeState();
    if (mode === "play")
        state.startedAt ??= performance.now();
    const { playerFlags } = state;
    if (mode === "play") recordPlayMove(ThrPAction.Unflag, cell);
    const wasFlagged = playerFlags.has(cell);
    if (wasFlagged)
        playerFlags.delete(cell);
    else
        playerFlags.add(cell);
    if (state.clicks !== null)
        ++state.clicks;
    render();
}

function startNewGame(rows, cols, mines, seed = null, generated = null) {
    if (seed)
        rng = { lo: seed.lo, hi: seed.hi };
    if (boardElement.contains(document.activeElement))
        document.activeElement.blur();
    playState = createPlayState(rows, cols, mines, generated);
    openPlay(mines / (rows * cols));
}

function openPlay(initialProbability) {
    clearThrPResult();
    boardPresses.clear();
    if (mode === "reviewer") reviewer.leave();
    mode = "play";
    hoveredCell = -1;
    scheduleProbabilityUpdate();
    if (initialProbability !== undefined && probabilityPending)
        probabilities = Array(playState.cells.length).fill(initialProbability);
    render();
    if (playState.won || playState.lost) showPlayResult();
    else setMessage(boardMessage, "");
}

async function playUntilNoSafe() {
    if (mode !== "play" || operationBusy || playState.lost || playState.won)
        return;
    const needsBoard = !playState.minefield;
    if (needsBoard && playState.mines > 0) {
        setMessage(boardMessage, "openedSafe", "success", 0);
        return;
    }
    search.clear();
    operationBusy = true;
    ++probabilityRevision;
    const startedAt = playState.startedAt ?? performance.now();
    render();
    setMessage(boardMessage, "openingSafe");
    try {
        const { nextSeed, ...generated } = needsBoard ? await generate(playState, 0) : {};
        const state = needsBoard ? { ...playState, ...generated } : playState;
        const result = await requestApi("/api/play-until-no-safe", {
            rows: state.rows, cols: state.cols, mines: state.mines, cells: state.cells,
            minefield: state.minefield, algo: shapeAlgo.value, includeProbabilities: probabilityDisplay.checked
        });
        const finishedAt = performance.now();
        const opened = [...state.cells].filter((value, cell) => value === "?" && result.cells[cell] !== "?").length;
        clearThrPResult();
        if (needsBoard) rng = nextSeed;
        if (opened > 0) recordPlayMove(null);
        // Game 批量逐格揭开。被自动清除的玩家旗也各计一次拔旗。
        playState = { ...state, rows: result.rows, cols: result.cols, mines: result.mines, minefield: result.minefield, cells: result.cells, clicks: state.clicks + opened, lost: result.lost, won: result.won, firstMove: state.firstMove && opened === 0 };
        if (opened > 0)
            playState.startedAt = startedAt;
        if (result.won || result.lost) playState.finishedAt = finishedAt;
        for (const cell of playState.playerFlags)
            if (result.cells[cell] !== "?") {
                playState.playerFlags.delete(cell);
                ++playState.clicks;
            }
        // 接口一次返回盘面和雷率，同一轮渲染写入，等待期间沿用原盘面的显示。
        probabilityPending = false;
        probabilities = result.probabilities ?? null;
        candidateCount = result.candidateCount ?? "";
        if (result.won || result.lost)
            showPlayResult();
        else
            setMessage(boardMessage, "openedSafe", "success", opened);
    } catch (error) {
        if (probabilityPending) scheduleProbabilityUpdate(true);
        setErrorMessage(boardMessage, error);
    } finally {
        operationBusy = false;
        render();
    }
}
