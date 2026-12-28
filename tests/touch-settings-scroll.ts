// The Settings window with more rows than fit: it has a scroll bar, and a
// finger scrolls it.
//
// It only listened to the mouse wheel and drew no scroll bar, so on a tablet
// the settings below the fold could not be reached and nothing said they were
// there. Pictures of the window are compared: the same scroll position with
// the same settings always draws the same pixels, so "back to the first
// picture" also proves a drag did not change a setting on its way.

import { readFileSync } from "fs";
import { captureWindowToPng, clickAt, launchSumatra, sendCommand, waitForFrame } from "./win-automation.ts";
import {
  clientToScreen,
  enumWindows,
  getClientRect,
  getWindowPid,
  getWindowRect,
  getWindowText,
  postMessage,
  sendMessage,
  setProcessDpiAware,
  sleep,
  WM_CLOSE,
  WM_MOUSELEAVE,
} from "./winapi.ts";
import { cmdId, runStandalone, tmpPath } from "./util.ts";
import { makeAppdata, waitFor } from "./touch-util.ts";

const WM_LBUTTONDOWN = 0x0201;
const WM_LBUTTONUP = 0x0202;
const WM_MOUSEMOVE = 0x0200;
// Windows doesn't let one process post or send WM_POINTER messages to another,
// and injected touch lands on the real screen (and fails when it is locked).
// Debug builds take these instead: WM_TEST_POINTER in src/SettingsWindow.cpp.
const kTouchDown = 0x8000 + 0x340;
const kTouchUpdate = kTouchDown + 1;
const kTouchUp = kTouchDown + 2;

const kNavDx = 240; // unscaled, from src/SettingsWindow.cpp
const kNavRowStep = 64;
const kListTop = 60;
const kRowDy = 72;

const lp = (x: number, y: number) => ((Math.round(y) & 0xffff) << 16) | (Math.round(x) & 0xffff);

export async function testit(): Promise<void> {
  setProcessDpiAware();
  const appdata = makeAppdata("touch-settings-scroll");
  // coasting is an animation, and Windows turns those off in remote sessions
  const proc = launchSumatra(["-appdata", appdata], { NEKTAR_TEST_ANIM: "1" });
  try {
    const frame = await waitForFrame(proc.pid, 30000);
    if (!frame) {
      throw new Error("no main window");
    }
    await sleep(1500);
    sendCommand(frame, cmdId("CmdOptions"));
    const wnd = await waitFor("Settings window", () => {
      let w = 0;
      enumWindows((h) => {
        if (getWindowPid(h) === proc.pid && getWindowText(h) === "Settings") {
          w = h;
          return false;
        }
        return true;
      });
      return w;
    });
    await sleep(700);
    const cr = getClientRect(wnd);
    const size = { dx: cr.right - cr.left, dy: cr.bottom - cr.top };
    const scale = size.dx / 860; // the client is 860 wide at 100%
    const s = (v: number) => Math.round(v * scale);

    let nShot = 0;
    const shot = async (what: string) => {
      await sleep(400);
      const path = tmpPath(`touch-settings-scroll-${++nShot}-${what}.png`);
      captureWindowToPng(wnd, path);
      return readFileSync(path);
    };
    const expect = (ok: boolean, what: string) => {
      if (!ok) {
        throw new Error(what);
      }
      console.log(`ok: ${what}`);
    };
    const finger = async (x: number, y0: number, y1: number, steps: number, stepMs: number, holdMs: number) => {
      const o = clientToScreen(wnd, 0, 0);
      const send = (msg: number, y: number) => {
        postMessage(wnd, msg, 7, lp(o.x + x, o.y + y));
      };
      send(kTouchDown, y0);
      for (let i = 1; i <= steps; i++) {
        await sleep(stepMs);
        send(kTouchUpdate, y0 + ((y1 - y0) * i) / steps);
      }
      await sleep(holdMs);
      send(kTouchUp, y1);
    };

    // Reading has more rows than fit
    await clickAt(wnd, s(120), s(16 + kNavRowStep + 30), 300);
    postMessage(wnd, WM_MOUSELEAVE, 0, 0);
    const top = await shot("top");
    const rowX = s(kNavDx + 150);

    // a slow drag up and the same drag down
    await finger(rowX, s(400), s(200), 10, 20, 200);
    const dragged = await shot("dragged");
    expect(!dragged.equals(top), "dragging the rows scrolls them");
    await finger(rowX, s(200), s(500), 10, 20, 200);
    expect((await shot("dragged-back")).equals(top), "dragging back returns to the top, with no setting changed");

    // a flick keeps going after the finger is gone
    await finger(rowX, s(400), s(330), 5, 12, 0);
    const early = tmpPath("touch-settings-scroll-flick.png");
    captureWindowToPng(wnd, early);
    const earlyPng = readFileSync(early);
    await sleep(1500);
    expect(!(await shot("flicked")).equals(earlyPng), "a flick keeps scrolling after the finger lifts");
    await finger(rowX, s(120), s(590), 10, 20, 200);
    await finger(rowX, s(120), s(590), 10, 20, 200);
    expect((await shot("top-again")).equals(top), "and can be dragged back to the top");

    // a tap still works: Smart margins, the fifth row, off and on again
    const y5 = s(kListTop + 4 * kRowDy + 36);
    await finger(rowX, y5, y5, 1, 30, 30);
    const tapped = await shot("tapped");
    expect(!tapped.equals(top), "a tap flips the switch");
    await finger(rowX, y5, y5, 1, 30, 30);
    expect((await shot("tapped-back")).equals(top), "a second tap flips it back");

    // the scroll bar: with a finger, to the bottom and back
    const barX = size.dx - s(8);
    await finger(barX, s(kListTop + 20), size.dy + s(100), 10, 20, 100);
    const bottom = await shot("bar-bottom");
    expect(!bottom.equals(top), "dragging the scroll bar with a finger scrolls");
    await finger(barX, size.dy - s(20), 0, 10, 20, 100);
    expect((await shot("bar-top")).equals(top), "and back to the top");

    // and with the mouse
    postMessage(wnd, WM_LBUTTONDOWN, 1, lp(barX, s(kListTop + 20)));
    await sleep(50);
    postMessage(wnd, WM_MOUSEMOVE, 1, lp(barX, size.dy + s(100)));
    await sleep(50);
    postMessage(wnd, WM_LBUTTONUP, 0, lp(barX, size.dy + s(100)));
    await sleep(100);
    postMessage(wnd, WM_MOUSELEAVE, 0, 0);
    expect((await shot("mouse-bottom")).equals(bottom), "the mouse drags it to the same bottom");
    if (getWindowRect(wnd).right === 0) {
      throw new Error("the Settings window went away");
    }
    postMessage(wnd, WM_CLOSE, 0, 0);
    await sleep(300);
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
