// Run by the engine inside QuickJS, after typescript.js. `host.read(name)` gives a file of the project or of
// TypeScript's library, or undefined.
import tsBlankSpace from "blank-space/index.js";

const ts = globalThis.ts;
const options = {
  strict: true,
  noEmit: true,
  target: ts.ScriptTarget.ES2022,
  module: ts.ModuleKind.ESNext,
  moduleResolution: ts.ModuleResolutionKind.Bundler,
  moduleDetection: ts.ModuleDetectionKind.Force,
  allowImportingTsExtensions: true,
  erasableSyntaxOnly: true,
  lib: ["lib.es2022.d.ts"],
  libReplacement: false,  // or it looks for its own library in the project's node_modules: some 800 files that are not there, for each script
  types: [],
  skipLibCheck: true,
};

const libraries = new Map();  // parsed once
let previous;

globalThis.compile = function (entry, types) {
  const sources = new Map([["/aether.d.ts", types]]);
  const read = name => {
    if (sources.has(name)) return sources.get(name);
    const text = globalThis.host.read(name);
    if (text !== undefined) sources.set(name, text);
    return text;
  };
  const host = {
    getSourceFile(name, language) {
      const library = name.startsWith("/lib/");
      if (library && libraries.has(name)) return libraries.get(name);
      const text = read(name);
      if (text === undefined) return undefined;
      const file = ts.createSourceFile(name, text, language, true);
      if (library) libraries.set(name, file);
      return file;
    },
    getDefaultLibFileName: () => "/lib/lib.es2022.d.ts",
    getDefaultLibLocation: () => "/lib",
    writeFile() {},
    getCurrentDirectory: () => "/project",
    getCanonicalFileName: name => name,
    useCaseSensitiveFileNames: () => true,
    getNewLine: () => "\n",
    fileExists: name => read(name) !== undefined,
    readFile: read,
    directoryExists: () => true,
    getDirectories: () => [],
  };
  const start = "/project/" + entry;
  const program = ts.createProgram(["/aether.d.ts", start], options, host, previous);
  previous = program;

  const errors = [];
  const report = (file, at, code, message) => {
    const e = { file: "", line: 0, column: 0, code, message, expected: "", found: "" };
    if (file) {
      const where = file.getLineAndCharacterOfPosition(at);
      e.file = file.fileName.replace(/^\/project\//, "");
      e.line = where.line + 1;
      e.column = where.character + 1;
    }
    let m;
    if ((m = /^Type '(.*?)' is not assignable to type '(.*?)'/.exec(message))) [e.found, e.expected] = [m[1], m[2]];
    else if ((m = /^Argument of type '(.*?)' is not assignable to parameter of type '(.*?)'/.exec(message))) [e.found, e.expected] = [m[1], m[2]];
    errors.push(e);
  };
  for (const d of ts.getPreEmitDiagnostics(program)) {
    if (errors.length >= 50) break;
    report(d.file, d.start, d.code, ts.flattenDiagnosticMessageText(d.messageText, "\n"));
  }

  const files = [];
  for (const file of program.getSourceFiles()) {
    if (!file.fileName.startsWith("/project/") || file.isDeclarationFile) continue;
    const path = file.fileName.slice("/project/".length);
    const code = /\.[mc]?js$/.test(path) ? file.text : tsBlankSpace(file.text, node =>
      report(file, node.getStart(file), 0, "this needs more than taking the types off (enum, namespace and constructor parameter properties are not supported)"));
    files.push({ path, code });
  }
  const main = program.getSourceFile(start);
  if (!main) errors.push({ file: entry, line: 0, column: 0, code: 0, message: "there is no such file", expected: "", found: "" });
  const warnings = [];
  for (const file of program.getSourceFiles())
    if (file.fileName.startsWith("/project/") && !file.isDeclarationFile) unsaved(file, program.getTypeChecker(), warnings);
  return { errors, warnings, files, params: main ? declared(main, report) : {} };
};

// A module-level `let` or `var` that a function assigns is state that a saved game does not hold.
function unsaved(file, checker, warnings) {
  const top = new Map();
  for (const statement of file.statements)
    if (ts.isVariableStatement(statement) && !(statement.declarationList.flags & ts.NodeFlags.Const))
      for (const d of statement.declarationList.declarations)
        if (ts.isIdentifier(d.name)) top.set(checker.getSymbolAtLocation(d.name), d.name);
  if (!top.size) return;
  const assigned = new Set();
  const targets = node => {
    if (ts.isIdentifier(node)) {
      const symbol = node.parent && ts.isShorthandPropertyAssignment(node.parent)
        ? checker.getShorthandAssignmentValueSymbol(node.parent) : checker.getSymbolAtLocation(node);
      if (top.has(symbol)) assigned.add(symbol);
    } else if (ts.isArrayLiteralExpression(node) || ts.isObjectLiteralExpression(node) || ts.isSpreadElement(node) || ts.isParenthesizedExpression(node) ||
               ts.isShorthandPropertyAssignment(node)) ts.forEachChild(node, targets);
    else if (ts.isPropertyAssignment(node)) targets(node.initializer);
  };
  const walk = (node, inside) => {
    if (inside) {
      if (ts.isBinaryExpression(node) && node.operatorToken.kind >= ts.SyntaxKind.FirstAssignment && node.operatorToken.kind <= ts.SyntaxKind.LastAssignment)
        targets(node.left);
      if ((ts.isPrefixUnaryExpression(node) || ts.isPostfixUnaryExpression(node)) &&
          (node.operator === ts.SyntaxKind.PlusPlusToken || node.operator === ts.SyntaxKind.MinusMinusToken)) targets(node.operand);
    }
    ts.forEachChild(node, child => walk(child, inside || ts.isFunctionLike(node)));
  };
  walk(file, false);
  for (const symbol of assigned) {
    const name = top.get(symbol), where = file.getLineAndCharacterOfPosition(name.getStart(file));
    warnings.push({ file: file.fileName.replace(/^\/project\//, ""), line: where.line + 1, column: where.character + 1, code: 0,
      message: name.text + " is not saved in a saved game; keep it in this.state", expected: "", found: "" });
  }
}

// A script may have methods of its own, so the types let any name through; a hook that was meant and misspelt would
// never be called. One letter off, two swapped, or "on_" and no such event.
const HOOKS = ["params", "state", "always", "start", "update", "ui", "on_ui", "on_enter", "on_leave", "on_message", "on_net", "on_arrive", "on_no_path", "on_author"];
function misspelt(file, object, report) {
  const names = object.properties.map(p => p.name?.getText(file).replace(/^["']|["']$/g, ""));
  const near = (a, b) => {
    if (Math.abs(a.length - b.length) > 1) return false;
    let i = 0;
    while (i < a.length && a[i] === b[i]) i++;
    const swapped = a.length === b.length && a[i] === b[i + 1] && a[i + 1] === b[i] && a.slice(i + 2) === b.slice(i + 2);
    return swapped || a.slice(i + 1) === b.slice(i + 1) || a.slice(i) === b.slice(i + 1) || a.slice(i + 1) === b.slice(i);
  };
  object.properties.forEach((p, k) => {
    const name = names[k];
    if (name === undefined || HOOKS.includes(name)) return;
    const meant = HOOKS.find(hook => hook.length > 3 && !names.includes(hook) && near(name, hook));
    if (meant || name.startsWith("on_"))
      report(file, p.getStart(file), 0, "there is no hook " + name + (meant ? "; did you mean " + meant + "?" : "; the hooks are " + HOOKS.slice(3).join(", ") + " (a method of your own takes another name)"));
  });
}

// The `params` of `export default script({...})`, read off the text: nothing is run.
function declared(file, report) {
  const out = {};
  const exported = file.statements.find(s => ts.isExportAssignment(s) && !s.isExportEquals);
  if (!exported) {
    report(file, 0, 0, "has no `export default script({...})`");
    return out;
  }
  const call = exported.expression;
  const object = ts.isCallExpression(call) ? call.arguments[0] : call;
  if (!object || !ts.isObjectLiteralExpression(object)) return out;
  misspelt(file, object, report);
  const params = object.properties.find(p => ts.isPropertyAssignment(p) && p.name.getText(file) === "params");
  if (!params || !ts.isObjectLiteralExpression(params.initializer)) return out;
  const number = node => ts.isNumericLiteral(node) ? Number(node.text)
    : ts.isPrefixUnaryExpression(node) && node.operator === ts.SyntaxKind.MinusToken && ts.isNumericLiteral(node.operand) ? -Number(node.operand.text)
    : undefined;
  const value = node => {
    if (number(node) !== undefined) return number(node);
    if (ts.isStringLiteralLike(node)) return node.text;
    if (node.kind === ts.SyntaxKind.TrueKeyword) return true;
    if (node.kind === ts.SyntaxKind.FalseKeyword) return false;
    if (ts.isArrayLiteralExpression(node) && node.elements.length === 3 && node.elements.every(e => number(e) !== undefined)) return node.elements.map(number);
    if (ts.isCallExpression(node) && ts.isIdentifier(node.expression)) {
      const [a, b, c] = node.arguments;
      if (node.expression.text === "entityRef" && a && ts.isStringLiteralLike(a)) return { entity: a.text };
      if (node.expression.text === "range" && a && b && c && [a, b, c].every(x => number(x) !== undefined)) return { range: [number(a), number(b), number(c)] };
    }
    return undefined;
  };
  for (const p of params.initializer.properties) {
    const v = ts.isPropertyAssignment(p) ? value(p.initializer) : undefined;
    if (v === undefined) report(file, p.getStart(file), 0, "a parameter's default is written out: a number, range(), boolean, string, [x, y, z] or entityRef(\"/path\")");
    else {
      out[p.name.getText(file).replace(/^["']|["']$/g, "")] = v;
      if (v.range && !(v.range[1] <= v.range[0] && v.range[0] <= v.range[2])) report(file, p.getStart(file), 0, "the default is outside its range");
    }
  }
  return out;
}
