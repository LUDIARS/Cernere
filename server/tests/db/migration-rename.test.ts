import { readdirSync, readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import { applyRenames, parseRenamedMigrations } from '../../src/db/migration-files.js';

const dir = new URL('../../../migrations/', import.meta.url);
const manifest = readFileSync(new URL('renamed-migrations.json', dir), 'utf8');
const files = readdirSync(dir).filter((f) => f.endsWith('.sql'));

describe('renamed-migrations.json (番号の重複を解いた改名)', () => {
  it('061_workload_authority は 087_workload_authority へ改名した', () => {
    expect(parseRenamedMigrations(manifest)).toEqual([['061_workload_authority', '087_workload_authority']]);
  });

  it('改名先は実在し、改名元は残っていない', () => {
    for (const [from, to] of parseRenamedMigrations(manifest)) {
      expect(files).toContain(`${to}.sql`);
      expect(files).not.toContain(`${from}.sql`);
    }
  });

  it('migration の番号は重複しない', () => {
    const numbers = files.map((f) => f.match(/^(\d+)/)?.[1]);
    expect(new Set(numbers).size).toBe(numbers.length);
  });

  it('適用済みの旧 version は新 version の適用済みとして扱う', () => {
    const applied = applyRenames(new Set(['060_x', '061_workload_authority']), parseRenamedMigrations(manifest));
    expect([...applied].sort()).toEqual(['060_x', '087_workload_authority']);
    expect(applyRenames(new Set(['060_x']), parseRenamedMigrations(manifest))).toEqual(new Set(['060_x']));
  });

  it('形の崩れた manifest は例外', () => {
    expect(parseRenamedMigrations(undefined)).toEqual([]);
    expect(() => parseRenamedMigrations('{"renames":[]}')).toThrow();
    expect(() => parseRenamedMigrations('{"renames":{"a":"a"}}')).toThrow();
    expect(() => parseRenamedMigrations('{"renames":{"a":1}}')).toThrow();
  });
});
