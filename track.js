import {byId, textElement} from "./view.js?t=1797994495";
import {cellCoordinate} from "./board.js?t=1797994495";
import {tr} from "./i18n.js?t=1797994495";

const types = {
    open:["domOpen","#a6d94c"], chord:["domChord","#5ea6f2"], flag:["domFlag","#d84a48"], unflag:["unflag","#8f9baa"]
};

export function follow(track, index) {
    const current = track.children[index];
    if (!current) return;
    const bounds = current.getBoundingClientRect();
    track.scrollTo({left:track.scrollLeft + bounds.left - track.getBoundingClientRect().left +
        (bounds.width - track.clientWidth) / 2, behavior:"smooth"});
}

export function initTrack(seek) {
    const track = byId("play-track");
    let dragging = false, last = -1, pending, frame;
    function scrub(event) {
        const x = event.clientX;
        const rect = track.getBoundingClientRect();
        const segment = document.elementFromPoint(x, rect.top + rect.height / 2)?.closest("#play-track button");
        if (!segment || last === +segment.dataset.index) return;
        last = pending = +segment.dataset.index;
        if (!frame) frame = requestAnimationFrame(() => {
            frame = 0;
            seek(pending);
        });
    }
    track.onpointerdown = event => {
        if (event.button || !event.target.closest("button")) return;
        track.setPointerCapture(event.pointerId);
        dragging = true;
        last = -1;
        scrub(event);
    };
    track.onpointermove = event => { if (dragging) scrub(event); };
    track.onlostpointercapture = () => {
        dragging = false;
        if (last >= 0) follow(track,last);
    };
    track.onclick = event => {
        if (!event.detail && event.target.closest("button")) seek(+event.target.dataset.index);
    };
    byId("play-prev").onclick = () => seek(null,-1);
    byId("play-next").onclick = () => seek(null,1);
    return play => {
        byId("history").hidden = !play.length;
        byId("steps").textContent = play.cursor + " / " + play.length;
        byId("play-prev").disabled = !play.cursor;
        byId("play-next").disabled = play.cursor === play.length;
        if (!play.length) return;
        const counts = {open:0,chord:0,flag:0,unflag:0};
        while (track.children.length > play.length + 1) track.lastChild.remove();
        for (let i = 0; i <= play.length; i++) {
            let bar = track.children[i];
            if (!bar) {
                bar = document.createElement("button");
                bar.dataset.index = i;
                track.append(bar);
            }
            const action = play.actions[i - 1];
            if (action) counts[action.kind]++;
            const [key,color] = action ? types[action.kind] : ["0","#c8cfda"];
            bar.style.setProperty("--grade",color);
            bar.title = action ? i + " · " + tr(key) + " " + cellCoordinate(action.cell,play) : "0";
            bar.setAttribute("aria-current", String(i === play.cursor));
            bar.classList.toggle("future",i > play.cursor);
        }
        const legend = byId("play-legend");
        legend.replaceChildren();
        for (const [kind,[key,color]] of Object.entries(types)) {
            if (kind === "unflag" && !counts[kind]) continue;
            const item = textElement("span",tr(key) + " " + counts[kind]);
            item.style.setProperty("--grade",color);
            legend.append(item);
        }
        if (!dragging) follow(track,play.cursor);
    };
}
