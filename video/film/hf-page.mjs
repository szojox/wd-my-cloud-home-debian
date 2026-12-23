// hf-page.mjs <project directory> <out.html> [hyperframes package directory]: the whole HyperFrames project as one page for nas-film
import { readdirSync, readFileSync, writeFileSync, statSync } from "node:fs"; import { join, resolve } from "node:path"; import { homedir } from "node:os"; import { pathToFileURL } from "node:url";
const [proj, out, pkg] = process.argv.slice(2); if (!out) { console.error("hf-page.mjs <project directory> <out.html> [hyperframes package directory]"); process.exit(2); }
const cache = process.env.npm_config_cache || (process.platform === "win32" ? join(process.env.LOCALAPPDATA, "npm-cache") : join(homedir(), ".npm")); let found = pkg ? [resolve(pkg)] : [];
if (!pkg) try { for (const d of readdirSync(join(cache, "_npx"))) { const p = join(cache, "_npx", d, "node_modules", "hyperframes"); try { found.push([statSync(join(p, "package.json")).mtimeMs, p]); } catch {} } found = found.sort((a, b) => b[0] - a[0]).map(x => x[1]); } catch {}
if (!found.length) { console.error("STOP: no hyperframes package. Run once: npx hyperframes --version"); process.exit(1); }
const dist = join(found[0], "dist"); let f; for (const n of readdirSync(dist)) if (/^bundleWithLocalizedFonts-.*\.js$/.test(n)) { const m = await import(pathToFileURL(join(dist, n))); f = m.bundleWithLocalizedFonts; }
if (!f) { console.error("STOP: this hyperframes version has no bundleWithLocalizedFonts"); process.exit(1); }
const w = await f(resolve(proj)); let html = typeof w === "string" ? w : w.html;
if (/<video[\s>]/i.test(html.replace(/<script[\s\S]*?<\/script>/gi, ""))) { console.error("STOP: the project has <video> elements. Chromium on the NAS cannot step through them frame by frame, render it on the computer"); process.exit(1); }
// libraries from the internet go into the page, so that the NAS needs no connection
for (const [whole, url] of [...html.matchAll(/<script[^>]*\ssrc="(https:\/\/[^"]+)"[^>]*><\/script>/g)]) { const r = await fetch(url); if (!r.ok) { console.error("STOP:", url, r.status); process.exit(1); } const code = (await r.text()).replaceAll("</script", "<\\/script"); html = html.replace(whole, () => "<script>" + code + "</script>"); console.log("included", url); }
if (/<audio[\s>]/i.test(html.replace(/<script[\s\S]*?<\/script>/gi, ""))) console.log("NOTE: the project has sound, but nas-film makes a silent film. See docs/07-video.md, Films");
writeFileSync(out, html); console.log(JSON.parse(readFileSync(join(found[0], "package.json"))).version, out, (html.length / 1048576).toFixed(1), "MB");
