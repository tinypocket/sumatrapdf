// The app was called SumatraPDF+ up to 3.7.68. Installing over such an install
// has to take its place - program, shortcuts, PATH - and the first start has to
// bring the user's data along without ever losing any.
//
// Runs the real installer (debug build) with every folder and registry key
// redirected: see NEKTAR_TEST_ROOT / NEKTAR_TEST_REGKEY.

import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { EXE, ROOT, runStandalone } from "./util.ts";
import { makePdf } from "./touch-util.ts";
import { findTopWindow, getWindowTextFull, postMessage, sleep, WM_CLOSE } from "./winapi.ts";

const kOldId = "SumatraPDFPlus";
const kUninst = String.raw`Software\Microsoft\Windows\CurrentVersion\Uninstall\\`.slice(0, -1) + kOldId;
const kRunKey = `Software\\NektarPDF-test-${process.pid}`;

type Case = {
  settings: string;
  name: string;
  root: string;
  key: string;
  env: Record<string, string>;
  local: string;
  oldInstall: string;
  oldData: string;
  newData: string;
};

function reg(...args: string[]): string {
  const p = Bun.spawnSync(["reg.exe", ...args], { stdout: "pipe", stderr: "ignore" });
  return p.exitCode === 0 ? p.stdout.toString() : "";
}

function check(c: Case, ok: boolean, what: string): void {
  if (!ok) {
    throw new Error(`${c.name}: ${what}`);
  }
}

const kDataFiles: Record<string, string> = {
  "sumatrapdfcache\\abc.png": "thumbnail",
  "smartmargins\\1.bin": "margins",
  "recovery\\doc.pdf": "unsaved drawing",
  "browser-visited.txt": "https://example.com/",
};
const kProgramFiles = ["SumatraPDF+.exe", "libsumatrapdf.dll", "PdfFilter.dll", "PdfPreview.dll", "sumatrapdf-tool.exe"];

function makeCase(name: string, installSubdir = ""): Case {
  const root = join(ROOT, "tests", "tmp", `renamed-install-${name}`);
  rmSync(root, { recursive: true, force: true });
  // the folders are named after their CSIDL numbers: 28 is %LOCALAPPDATA%
  const local = join(root, "28");
  const oldData = join(local, "SumatraPDF+");
  const oldInstall = installSubdir ? join(root, installSubdir) : oldData;
  const key = `${kRunKey}\\${name}`;
  const env = { ...process.env, NEKTAR_TEST_ROOT: root, NEKTAR_TEST_REGKEY: key } as Record<string, string>;
  const c: Case = { name, root, key, env, local, oldInstall, oldData, newData: join(local, "NektarPDF"), settings: "" };

  for (const [rel, content] of Object.entries(kDataFiles)) {
    mkdirSync(join(oldData, rel, ".."), { recursive: true });
    writeFileSync(join(oldData, rel), content);
  }
  const settings = [
    "SmartMargins = true",
    "CheckForUpdates = false",
    "RestoreSession = false",
    "RestoreSessionDefaultMigrated = true",
    "FileStates [",
    "\t[",
    `\t\tFilePath = ${join(oldData, "Saved", "own.pdf")}`,
    "\t\tFavorites [",
    "\t\t\t[",
    "\t\t\t\tName = My favorite",
    "\t\t\t\tPageNo = 7",
    "\t\t\t]",
    "\t\t]",
    "\t\tIsPinned = true",
    "\t]",
    "]",
    // what an update leaves behind so that the open documents come back
    "ReopenOnce = SessionData",
    "SessionData [",
    "\t[",
    "\t\tTabStates [",
    "\t\t\t[",
    `\t\t\t\tFilePath = ${join(oldData, "Saved", "own.pdf")}`,
    "\t\t\t\tDisplayMode = continuous",
    "\t\t\t\tPageNo = 2",
    "\t\t\t\tZoom = fit page",
    "\t\t\t\tRotation = 0",
    "\t\t\t\tScrollPos = -1 -1",
    "\t\t\t\tShowToc = false",
    "\t\t\t]",
    "\t\t]",
    "\t\tTabIndex = 1",
    "\t\tWindowState = 1",
    "\t\tWindowPos = 100 60 900 800",
    "\t\tSidebarDx = 0",
    "\t]",
    "]",
    "",
  ].join("\r\n");
  writeFileSync(join(oldData, "SumatraPDF-settings.txt"), settings);
  c.settings = settings;
  mkdirSync(join(oldData, "Saved"), { recursive: true });
  writeFileSync(join(oldData, "Saved", "own.pdf"), makePdf(3, false));

  mkdirSync(oldInstall, { recursive: true });
  for (const f of kProgramFiles) {
    writeFileSync(join(oldInstall, f), "old program");
  }
  // desktop, start menu and the taskbar
  const taskbar = join(root, "26", "Microsoft", "Internet Explorer", "Quick Launch", "User Pinned", "TaskBar");
  for (const dir of [join(root, "0"), join(root, "2"), taskbar]) {
    mkdirSync(dir, { recursive: true });
    writeFileSync(join(dir, "SumatraPDF+.lnk"), "old shortcut");
  }
  const user = `HKCU\\${key}\\user`;
  reg("add", `${user}\\${kUninst}`, "/v", "InstallLocation", "/d", oldInstall, "/f");
  reg("add", `${user}\\${kUninst}`, "/v", "DisplayName", "/d", "SumatraPDF+", "/f");
  reg("add", `${user}\\Environment`, "/v", "Path", "/t", "REG_EXPAND_SZ", "/d", `C:\\other;${oldInstall}`, "/f");
  return c;
}

async function installSilently(c: Case): Promise<void> {
  const p = Bun.spawn([EXE, "-install", "-silent"], { env: c.env, stdout: "ignore", stderr: "ignore" });
  const code = await Promise.race([p.exited, sleep(60000).then(() => -1)]);
  if (code === -1) {
    p.kill();
  }
  check(c, code === 0, `the installer failed with ${code}`);
}

// start the installed app, wait for its window, close it; returns its title
async function startApp(c: Case, exe: string): Promise<string> {
  const p = Bun.spawn([exe], { env: c.env, stdout: "ignore", stderr: "ignore" });
  let frame = 0;
  for (let i = 0; i < 100 && !frame; i++) {
    await sleep(200);
    frame = findTopWindow(p.pid, "SUMATRA_PDF_FRAME");
  }
  check(c, frame !== 0, "the installed app did not start");
  await sleep(3000);
  const title = getWindowTextFull(frame);
  postMessage(frame, WM_CLOSE, 0, 0);
  const exited = await Promise.race([p.exited.then(() => true), sleep(10000).then(() => false)]);
  if (!exited) {
    p.kill();
    await p.exited;
  }
  return title;
}

function checkInstalled(c: Case, installDir: string): void {
  check(c, existsSync(join(installDir, "NektarPDF.exe")), `no NektarPDF.exe in ${installDir}`);
  for (const f of kProgramFiles) {
    const inPlace = c.oldInstall === installDir && f !== "SumatraPDF+.exe";
    check(c, inPlace || !existsSync(join(c.oldInstall, f)), `the old ${f} is still there`);
  }
  for (const dir of ["0", "2"]) {
    check(c, existsSync(join(c.root, dir, "NektarPDF.lnk")), `no new shortcut in ${dir}`);
    check(c, !existsSync(join(c.root, dir, "SumatraPDF+.lnk")), `the old shortcut is still in ${dir}`);
  }
  const pin = join(c.root, "26", "Microsoft", "Internet Explorer", "Quick Launch", "User Pinned", "TaskBar", "SumatraPDF+.lnk");
  check(c, readFileSync(pin).toString("latin1").replaceAll("\0", "").includes("NektarPDF.exe"), "the taskbar button still opens the old program");
  const user = `HKCU\\${c.key}\\user`;
  const uninst = reg("query", `${user}\\${kUninst}`);
  check(c, /DisplayName\s+REG_SZ\s+NektarPDF\r/.test(uninst), "Windows' list of apps doesn't say NektarPDF");
  check(c, uninst.includes(installDir), "the install location wasn't updated");
  const path = reg("query", `${user}\\Environment`, "/v", "Path");
  check(c, path.includes("C:\\other") && path.includes(installDir), `PATH is wrong: ${path}`);
  check(c, c.oldInstall === installDir || !path.includes(`${c.oldInstall}\r`), `PATH still has the old folder: ${path}`);
  // the id by which Windows remembers the default app stays, and opens the new program
  const cmd = reg("query", `${user}\\Software\\Classes\\${kOldId}.pdf\\shell\\open\\command`);
  check(c, cmd.includes(join(installDir, "NektarPDF.exe")), `PDFs don't open with the new program: ${cmd}`);
}

function checkDataMoved(c: Case): void {
  for (const [rel, content] of Object.entries(kDataFiles)) {
    // the app may drop or rewrite a file of its own once it runs, but these
    // have contents it leaves alone
    const path = join(c.newData, rel);
    check(c, existsSync(path) && readFileSync(path, "utf8").startsWith(content), `${rel} didn't come along`);
  }
  const s = readFileSync(join(c.newData, "SumatraPDF-settings.txt"), "utf8");
  check(c, s.includes("SmartMargins = true") && s.includes("My favorite"), "settings or favorites are missing");
  check(c, s.includes(join(c.newData, "Saved", "own.pdf")), "a path inside the old folder wasn't updated");
}

// the old folder keeps nothing but the original settings, unchanged
function checkOnlyBackupLeft(c: Case): void {
  const left = readdirSync(c.oldData);
  check(c, left.join() === "SumatraPDF-settings.before-NektarPDF.txt", `left in the old folder: ${left}`);
  check(c, readFileSync(join(c.oldData, left[0]), "utf8") === c.settings, "the backup of the settings isn't the original");
}

async function plainUpdate(): Promise<void> {
  const c = makeCase("plain");
  await installSilently(c);
  checkInstalled(c, c.newData);
  check(c, existsSync(join(c.oldData, "SumatraPDF-settings.txt")), "the installer touched the user's settings");
  const title = await startApp(c, join(c.newData, "NektarPDF.exe"));
  checkDataMoved(c);
  check(c, title.includes("own.pdf"), `the open document didn't come back: "${title}"`);
  const s = readFileSync(join(c.newData, "SumatraPDF-settings.txt"), "utf8");
  check(c, /PageNo = 2\r?\n/.test(s), "the document lost its page");
  checkOnlyBackupLeft(c);

  // a second start leaves everything as it is
  await startApp(c, join(c.newData, "NektarPDF.exe"));
  checkDataMoved(c);
}

// ids of the running copies of exe; by full path, so never a copy of the user's
function pidsOf(exe: string): number[] {
  const cmd = `(Get-Process NektarPDF -ErrorAction SilentlyContinue | Where-Object Path -eq '${exe}').Id`;
  const p = Bun.spawnSync(["pwsh", "-NoProfile", "-c", cmd], { stdout: "pipe", stderr: "ignore" });
  return p.stdout.toString().split(/\s+/).filter(Boolean).map(Number);
}

// what the update button does: the installer starts the new program by itself
async function automaticUpdate(): Promise<void> {
  const c = makeCase("automatic");
  const exe = join(c.newData, "NektarPDF.exe");
  const p = Bun.spawn([EXE, "-fast-install"], { env: c.env, stdout: "ignore", stderr: "ignore" });
  let pid = 0;
  let title = "";
  try {
    for (let i = 0; i < 60 && !title.includes("own.pdf"); i++) {
      await sleep(500);
      pid = pid || (existsSync(exe) && pidsOf(exe)[0]) || 0;
      const frame = pid ? findTopWindow(pid, "SUMATRA_PDF_FRAME") : 0;
      title = frame ? getWindowTextFull(frame) : "";
    }
    check(c, pid !== 0, "the installer didn't start the new program");
    check(c, title.includes("own.pdf"), `the open document didn't come back: "${title}"`);
    postMessage(findTopWindow(pid, "SUMATRA_PDF_FRAME"), WM_CLOSE, 0, 0);
    for (let i = 0; i < 20 && pidsOf(exe).length > 0; i++) {
      await sleep(300);
    }
  } finally {
    p.kill();
    for (const left of pidsOf(exe)) {
      process.kill(left);
    }
  }
  checkInstalled(c, c.newData);
  checkDataMoved(c);
  checkOnlyBackupLeft(c);

  // and it can be removed again. A release build goes on in a copy of itself
  // elsewhere; a debug build doesn't, and couldn't delete its own file
  const user = `HKCU\\${c.key}\\user`;
  check(c, reg("query", `${user}\\${kUninst}`).includes(c.newData), "not registered where it should be");
  const un = Bun.spawn([EXE, "-uninstall", "-silent"], { env: c.env, stdout: "ignore", stderr: "ignore" });
  await Promise.race([un.exited, sleep(15000)]);
  for (let i = 0; i < 40 && existsSync(c.newData); i++) {
    await sleep(300);
  }
  check(c, !existsSync(c.newData), "uninstalling left the program folder");
  check(c, reg("query", `${user}\\${kUninst}`) === "", "uninstalling left it in Windows' list of apps");
  for (const dir of ["0", "2"]) {
    check(c, !existsSync(join(c.root, dir, "NektarPDF.lnk")), `uninstalling left the shortcut in ${dir}`);
  }
  check(c, !reg("query", `${user}\\Environment`, "/v", "Path").includes(c.newData), "uninstalling left the PATH entry");
}

// an unreadable file must neither stop the move nor be deleted
async function lockedFile(): Promise<void> {
  const c = makeCase("locked");
  const user = `HKCU\\${c.key}\\user`;
  await installSilently(c);
  const locked = join(c.oldData, "smartmargins", "1.bin");
  Bun.spawnSync(["icacls.exe", locked, "/deny", `${process.env.USERNAME}:(R)`], { stdout: "ignore" });
  try {
    await startApp(c, join(c.newData, "NektarPDF.exe"));
  } finally {
    Bun.spawnSync(["icacls.exe", locked, "/remove:d", process.env.USERNAME!], { stdout: "ignore" });
  }
  check(c, readFileSync(locked, "utf8") === "margins", "a file that couldn't be copied was lost");
  check(c, existsSync(join(c.newData, "SumatraPDF-settings.txt")), "one bad file stopped the whole move");
  check(c, !existsSync(join(c.oldData, "recovery", "doc.pdf")), "a copied file was left behind");
  check(c, reg("query", `${user}\\${kUninst}`) !== "", "not registered");
}

// a program folder of the user's choice, and data in the usual place
async function customFolder(): Promise<void> {
  const c = makeCase("custom", "Apps\\Readers");
  writeFileSync(join(c.oldInstall, "somebody else's.txt"), "keep");
  await installSilently(c);
  checkInstalled(c, c.oldInstall);
  check(c, existsSync(join(c.oldInstall, "somebody else's.txt")), "deleted a file that isn't ours");
  await startApp(c, join(c.oldInstall, "NektarPDF.exe"));
  checkDataMoved(c);
}

// installed for everybody: Program Files (38), HKLM, the shared desktop (25)
// and start menu (23), with each user's data in their own folder
async function allUsers(): Promise<void> {
  const c = makeCase("allusers", "38\\SumatraPDF+");
  const user = `HKCU\\${c.key}\\user`;
  const machine = `HKCU\\${c.key}\\machine`;
  const env = "SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";
  reg("delete", `${user}\\${kUninst}`, "/f");
  reg("add", `${machine}\\${kUninst}`, "/v", "InstallLocation", "/d", c.oldInstall, "/f");
  reg("add", `${machine}\\${env}`, "/v", "Path", "/t", "REG_EXPAND_SZ", "/d", `C:\\other;${c.oldInstall}`, "/f");
  for (const dir of ["25", "23"]) {
    mkdirSync(join(c.root, dir), { recursive: true });
    writeFileSync(join(c.root, dir, "SumatraPDF+.lnk"), "old shortcut");
  }
  await installSilently(c);
  const dir = join(c.root, "38", "NektarPDF");
  check(c, existsSync(join(dir, "NektarPDF.exe")), "not installed next to the old one");
  check(c, !existsSync(c.oldInstall), "the old program folder is still there");
  check(c, reg("query", `${machine}\\${kUninst}`).includes(dir), "not registered for all users");
  check(c, !reg("query", `${user}\\${kUninst}`).includes("InstallLocation"), "registered a second time for this user");
  const path = reg("query", `${machine}\\${env}`, "/v", "Path");
  check(c, path.includes(dir) && !path.includes(c.oldInstall), `PATH is wrong: ${path}`);
  for (const d of ["25", "23"]) {
    check(c, existsSync(join(c.root, d, "NektarPDF.lnk")), `no new shortcut in ${d}`);
    check(c, !existsSync(join(c.root, d, "SumatraPDF+.lnk")), `the old shortcut is still in ${d}`);
  }
  const title = await startApp(c, join(dir, "NektarPDF.exe"));
  check(c, title.includes("own.pdf"), `the open document didn't come back: "${title}"`);
  checkDataMoved(c);
  checkOnlyBackupLeft(c);
}

// The usual case: nothing in the settings points into the old folder, so there
// is nothing to replace in them. 3.7.69 wrote garbage then and deleted the
// original, which lost people's settings.
async function noPathInside(): Promise<void> {
  const c = makeCase("nopath");
  const old = join(c.oldData, "SumatraPDF-settings.txt");
  let text = readFileSync(old, "utf8").replaceAll(`${c.oldData}\\`, "C:\\Users\\somebody\\Books\\");
  const books: string[] = [];
  for (let i = 0; i < 500; i++) {
    books.push("\t[", `\t\tFilePath = C:\\Users\\somebody\\Books\\book ${i}.pdf`, "\t\tOpenCount = 3", "\t]");
  }
  text = text.replace("FileStates [\r\n", `FileStates [\r\n${books.join("\r\n")}\r\n`);
  writeFileSync(old, text);
  c.settings = text;
  await installSilently(c);
  await startApp(c, join(c.newData, "NektarPDF.exe"));
  const s = readFileSync(join(c.newData, "SumatraPDF-settings.txt"), "utf8");
  check(c, s.includes("SmartMargins = true") && s.includes("My favorite"), "settings or favorites are lost");
  const n = new Set(s.match(/book \d+\.pdf/g)).size;
  check(c, n === 500, `only ${n} of 500 recent files came along`);
  checkOnlyBackupLeft(c);
}

// settings made under the new name are never replaced by the old ones
async function newSettingsWin(): Promise<void> {
  const c = makeCase("already");
  await installSilently(c);
  mkdirSync(c.newData, { recursive: true });
  writeFileSync(join(c.newData, "SumatraPDF-settings.txt"), "SmartMargins = false\r\nCheckForUpdates = false\r\n");
  await startApp(c, join(c.newData, "NektarPDF.exe"));
  const s = readFileSync(join(c.newData, "SumatraPDF-settings.txt"), "utf8");
  check(c, !s.includes("My favorite"), "settings made under the new name were replaced");
  check(c, readFileSync(join(c.oldData, "SumatraPDF-settings.txt"), "utf8").includes("My favorite"), "the old settings are gone");
}

export async function testit(): Promise<void> {
  try {
    const res = await Promise.allSettled([plainUpdate(), automaticUpdate(), lockedFile(), customFolder(), allUsers(), noPathInside(), newSettingsWin()]);
    const errors = res.filter((r) => r.status === "rejected").map((r) => (r as PromiseRejectedResult).reason?.message);
    if (errors.length > 0) {
      throw new Error(errors.join("\n"));
    }
  } finally {
    reg("delete", `HKCU\\${kRunKey}`, "/f");
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
