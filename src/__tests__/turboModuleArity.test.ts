/**
 * Every call of a TurboModule method passes every declared parameter.
 *
 * The Android TurboModule interop checks the argument count against the Kotlin
 * method and throws ("called with 6 arguments (expected argument count: 7)")
 * when a trailing optional parameter of the spec is left out, although
 * TypeScript accepts the shorter call. So a parameter added at the end of a
 * spec method breaks every call site that does not pass it explicitly.
 */
import * as path from 'path';
import * as ts from 'typescript';

const SRC = path.resolve(__dirname, '..');
const SPEC_FILE = path.join(SRC, 'NativeSherpaOnnx.ts');

function sourceFiles(): string[] {
  const out: string[] = [];
  const walk = (dir: string) => {
    for (const e of ts.sys.readDirectory(
      dir,
      ['.ts', '.tsx'],
      ['**/__tests__/**', '**/*.test.ts', '**/*.test.tsx']
    )) {
      out.push(e);
    }
  };
  walk(SRC);
  return out;
}

describe('TurboModule call arity', () => {
  it('passes every spec parameter at every call site', () => {
    const files = sourceFiles();
    const program = ts.createProgram(files, {
      target: ts.ScriptTarget.ES2020,
      module: ts.ModuleKind.ESNext,
      moduleResolution: ts.ModuleResolutionKind.Node10,
      jsx: ts.JsxEmit.React,
      strict: false,
      noEmit: true,
      skipLibCheck: true,
      allowJs: false,
    });
    const checker = program.getTypeChecker();
    const mismatches: string[] = [];
    let checked = 0;
    for (const sf of program.getSourceFiles()) {
      if (!sf.fileName.startsWith(SRC) || sf.fileName.includes('__tests__')) {
        continue;
      }
      const visit = (node: ts.Node) => {
        if (
          ts.isCallExpression(node) &&
          ts.isPropertyAccessExpression(node.expression)
        ) {
          const sym = checker.getSymbolAtLocation(node.expression.name);
          const decl = sym?.declarations?.[0];
          if (
            decl &&
            ts.isMethodSignature(decl) &&
            decl.getSourceFile().fileName === SPEC_FILE &&
            ts.isInterfaceDeclaration(decl.parent) &&
            decl.parent.name.text === 'Spec'
          ) {
            checked += 1;
            const spread = node.arguments.some((a) => ts.isSpreadElement(a));
            if (!spread && node.arguments.length !== decl.parameters.length) {
              const { line } = sf.getLineAndCharacterOfPosition(
                node.getStart()
              );
              mismatches.push(
                `${path.relative(SRC, sf.fileName)}:${line + 1} ${
                  node.expression.name.text
                }: ${node.arguments.length} of ${decl.parameters.length}`
              );
            }
          }
        }
        ts.forEachChild(node, visit);
      };
      visit(sf);
    }
    expect(checked).toBeGreaterThan(100);
    expect(mismatches).toEqual([]);
  }, 120_000);

  it('passes every spec parameter at the direct native calls of the release checks', () => {
    // releaseChecks.ts types the module as `any`, so the checker cannot resolve these calls:
    // match `native.<method>(...)` by name against the spec.
    const file = path.resolve(__dirname, '../../example/src/releaseChecks.ts');
    const program = ts.createProgram([SPEC_FILE, file], {
      target: ts.ScriptTarget.ES2020,
      module: ts.ModuleKind.ESNext,
      moduleResolution: ts.ModuleResolutionKind.Node10,
      jsx: ts.JsxEmit.React,
      strict: false,
      noEmit: true,
      skipLibCheck: true,
      noResolve: true,
    });
    const specSf = program.getSourceFile(SPEC_FILE)!;
    const specMethods = new Map<string, number>();
    const collect = (node: ts.Node) => {
      if (ts.isInterfaceDeclaration(node) && node.name.text === 'Spec') {
        for (const m of node.members) {
          if (ts.isMethodSignature(m) && ts.isIdentifier(m.name)) {
            specMethods.set(m.name.text, m.parameters.length);
          }
        }
      }
      ts.forEachChild(node, collect);
    };
    collect(specSf);
    const sf = program.getSourceFile(file)!;
    const mismatches: string[] = [];
    let checked = 0;
    const visit = (node: ts.Node) => {
      if (
        ts.isCallExpression(node) &&
        ts.isPropertyAccessExpression(node.expression) &&
        ts.isIdentifier(node.expression.expression) &&
        node.expression.expression.text === 'native'
      ) {
        const name = node.expression.name.text;
        const expected = specMethods.get(name);
        if (expected !== undefined) {
          checked += 1;
          const spread = node.arguments.some((a) => ts.isSpreadElement(a));
          if (!spread && node.arguments.length !== expected) {
            const { line } = sf.getLineAndCharacterOfPosition(node.getStart());
            mismatches.push(
              `releaseChecks.ts:${line + 1} ${name}: ${
                node.arguments.length
              } of ${expected}`
            );
          }
        }
      }
      ts.forEachChild(node, visit);
    };
    visit(sf);
    expect(checked).toBeGreaterThan(20);
    expect(mismatches).toEqual([]);
  }, 60_000);
});
