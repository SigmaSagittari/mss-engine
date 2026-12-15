import {tr, translatedText} from "./i18n.js";
export const byId = id => document.getElementById(id);
function textElement(tag, text, className) {
    const element = document.createElement(tag);
    if (className) element.className = className;
    element.textContent = text;
    return element;
}

function updateText(element, text) {
    const node = element.firstChild;
    if (!(node instanceof Text) || node !== element.lastChild) {
        element.textContent = text;
        return;
    }
    const previous = node.data;
    if (previous === text) return;
    const { anchorNode, anchorOffset, focusNode, focusOffset } = getSelection();
    if (!previous || (anchorNode !== node && focusNode !== node)) {
        node.data = text;
        return;
    }
    // 按选区端点分段，先插入新字再删旧字，让浏览器移动端点并继续拖选。
    const anchor = anchorNode === node ? anchorOffset : 0;
    const focus = focusNode === node ? focusOffset : 0;
    let end = previous.length;
    let nextEnd = text.length;
    for (const start of [Math.max(anchor, focus), Math.min(anchor, focus), 0]) {
        const nextStart = start === previous.length ? text.length : Math.min(start, text.length);
        const replacement = text.slice(nextStart, nextEnd);
        if (previous.slice(start, end) !== replacement) {
            node.insertData(start, replacement);
            node.deleteData(start + replacement.length, end - start);
        }
        end = start;
        nextEnd = nextStart;
    }
}

function setLocalizedText(element, key = "", ...args) {
    if (key) translatedText.set(element, [key, args]);
    else translatedText.delete(element);
    updateText(element, key ? tr(key, ...args) : "");
}

export {textElement, updateText, setLocalizedText};
