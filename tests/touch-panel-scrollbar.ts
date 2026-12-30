// The side panel's scroll bar can be grabbed with a mouse, and the divider
// beside it still resizes the panel.
//
// The divider's drag area is a window of its own, wider than the line it
// draws, and used to be centered on that line. The half over the panel covered
// the whole scroll bar: the mouse only ever got the resize arrow there.

import { dlopen, FFIType } from "bun:ffi";
import { launchSumatra, waitForFrame } from "./win-automation.ts";
import {
  clientToScreen,
  getWindowRect,
  postMessage,
  sendMessage,
  setProcessDpiAware,
  sleep,
  WM_CLOSE,
} from "./winapi.ts";
import { runStandalone } from "./util.ts";
import { findTouchWindows, makeAppdata, waitFor, writePdfWithToc } from "./touch-util.ts";

const u32 = dlopen("user32.dll", {
  // a POINT is passed by value, as x | y << 32
  ChildWindowFromPointEx: { args: [FFIType.u64, FFIType.u64, FFIType.u32], returns: FFIType.u64 },
});
const CWP_SKIPINVISIBLE = 1;

export async function testit(): Promise<void> {
  setProcessDpiAware();
  const pdf = writePdfWithToc("touch-panel-scrollbar.pdf", 4);
  const appdata = makeAppdata("touch-panel-scrollbar", { sidebarOpen: true });
  const proc = launchSumatra(["-appdata", appdata, pdf]);
  try {
    const frame = await waitForFrame(proc.pid, 30000);
    if (!frame) {
      throw new Error("no main window");
    }
    const panel = await waitFor("bookmarks panel", () => findTouchWindows(frame).panel);
    await sleep(1500);
    const origin = clientToScreen(frame, 0, 0);
    // the topmost of the main window's children at a point on the screen
    const childAt = (x: number, y: number) => {
      const pt = (BigInt((y - origin.y) >>> 0) << 32n) | BigInt((x - origin.x) >>> 0);
      return Number(u32.symbols.ChildWindowFromPointEx(frame, pt, CWP_SKIPINVISIBLE));
    };
    const pr = getWindowRect(panel);
    const midY = Math.round((pr.top + pr.bottom) / 2);
    for (let dx = 1; dx <= 40; dx++) {
      if (childAt(pr.right - dx, midY) !== panel) {
        throw new Error(`the panel is covered ${dx} px from its right edge, where its scroll bar is`);
      }
    }

    // the divider starts right there
    const splitter = childAt(pr.right + 1, midY);
    const sr = getWindowRect(splitter);
    if (splitter === panel || sr.left !== pr.right || sr.right - sr.left < 20) {
      throw new Error(`no divider beside the panel: ${JSON.stringify(sr)}`);
    }
    const lp = (x: number, y: number) => ((y & 0xffff) << 16) | (x & 0xffff);
    postMessage(splitter, 0x0201, 1, lp(2, 200));
    await sleep(100);
    // the divider moves along, so positions are relative to where it is then
    postMessage(splitter, 0x0200, 1, lp(62, 200));
    await sleep(400);
    const moved = getWindowRect(splitter).left - sr.left;
    postMessage(splitter, 0x0202, 0, lp(62 - moved, 200));
    await sleep(400);
    const grown = getWindowRect(panel).right - pr.right;
    if (grown !== 60) {
      throw new Error(`dragging the divider by 60 px widened the panel by ${grown}`);
    }
    // and nothing jumped: they still touch
    if (getWindowRect(splitter).left !== getWindowRect(panel).right) {
      throw new Error("the divider is not at the panel's edge after the drag");
    }
  } finally {
    try {
      const frame = await waitForFrame(proc.pid, 2000);
      if (frame) {
        sendMessage(frame, WM_CLOSE, 0, 0);
      }
    } catch {
      // closing is best effort; the kill below is the backstop
    }
    await sleep(1000);
    try {
      proc.kill();
    } catch {
      // already gone
    }
    await proc.exited;
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
