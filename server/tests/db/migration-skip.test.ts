import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { describe, expect, it } from 'vitest';
import {
  listMigrationFiles,
  migrationVersion,
  resolveSkippedMigrations,
  skippedMigrationsFromEnv,
} from '../../src/db/migration-files.js';

const migrationsDir = fileURLToPath(new URL('../../../migrations', import.meta.url));
const manifest = readFileSync(new URL('../../../migrations/consumer-migrations.json', import.meta.url), 'utf8');
const known = listMigrationFiles(migrationsDir).map(migrationVersion);

describe('CERNERE_MIGRATIONS_SKIP (利用先の migration を飛ばす)', () => {
  it('未設定・空なら何も飛ばさない', () => {
    expect(resolveSkippedMigrations(undefined, known, manifest).size).toBe(0);
    expect(resolveSkippedMigrations(' , ', known, manifest).size).toBe(0);
  });

  it('glab は空の DB に通らない 075〜079 をまとめて指す', () => {
    expect([...resolveSkippedMigrations('glab', known, manifest)].sort()).toEqual([
      '075_consolidate_glab_registration',
      '076_glab_signup_field_history',
      '077_remove_retired_educationlab',
      '078_glab_profile_columns',
      '079_glab_alumni_registration',
    ]);
  });

  it('version そのものも受け、まとまりと混ぜられる', () => {
    const skipped = resolveSkippedMigrations('074_education_lab_signup_fields, glab', known, manifest);
    expect(skipped.has('074_education_lab_signup_fields')).toBe(true);
    expect(skipped.size).toBe(6);
  });

  it('知らない名前・存在しない version は例外 (綴りの誤りで黙って適用しない)', () => {
    expect(() => resolveSkippedMigrations('glba', known, manifest)).toThrow(/unknown migration or group "glba"/);
    expect(() => resolveSkippedMigrations('999_nothing', known, manifest)).toThrow(/999_nothing/);
  });

  it('まとまりの中身は実在する migration だけ', () => {
    const groups = (JSON.parse(manifest) as { groups: Record<string, string[]> }).groups;
    for (const versions of Object.values(groups)) {
      for (const version of versions) expect(known).toContain(version);
    }
  });

  it('migrations ディレクトリから読む', () => {
    expect(skippedMigrationsFromEnv(migrationsDir, 'glab').size).toBe(5);
    expect(skippedMigrationsFromEnv(migrationsDir, undefined).size).toBe(0);
  });
});
