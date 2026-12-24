// Node 24, with zod installed under server/. Only evaluate the pure policies.
// The observer imports and generated wrappers are excluded in memory.
import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import { createRequire, registerHooks } from 'node:module';
import { pathToFileURL } from 'node:url';
const root = new URL('../../server/', import.meta.url);
const require = createRequire(new URL('package.json', root));
const zod = pathToFileURL(require.resolve('zod')).href;
registerHooks({
  resolve(specifier, context, next) {
    if (context.parentURL?.startsWith(root.href)) {
      if (specifier === 'zod') return next(zod, context);
      if (specifier.startsWith('.') && specifier.endsWith('.js')) {
        const ts = new URL(specifier.slice(0, -3) + '.ts', context.parentURL);
        if (existsSync(ts)) return { url: ts.href, shortCircuit: true };
      }
    }
    return next(specifier, context);
  },
  load(url, context, next) {
    if (!url.startsWith(root.href) || !url.endsWith('.ts')) return next(url, context);
    const body = readFileSync(new URL(url), 'utf8').split('\n').filter(line => !line.includes('augur-inject')).join('\n');
    return {shortCircuit: true, format: 'module-typescript', source: body};
  },
});
const policy = file => import(new URL('src/signup-fields/' + file + '.ts', root));
const { readSignupFieldsDeclaration } = await policy('declaration-schema');
const { evaluateSignupFields } = await policy('requirement');
const { validateSignupFieldValues } = await policy('values');
const glab = JSON.parse(readFileSync(new URL('service/glab/schema.json', root)));
const declaration = readSignupFieldsDeclaration(glab.signup_fields);
const columns = Object.fromEntries(declaration.fields.map(f =>
  [f.column, {type: glab.user_data.columns[f.column].type, module: glab.user_data.columns[f.column].module}]));
const seen = {version: 2, columns: ['name', 'role_title', 'department_name']};
const requirement = evaluateSignupFields({declaration, columns, consent: null, values: {}, deniedModules: new Set(), seen});
const records = [
  {}, {member_type: 'student', name: ' N ', role_title: 'M'},
  {member_type: 'student', name: ' N ', role_title: 'M', department_name: 'Games', grade: ' 2 ', company: 'hidden'},
  {member_type: 'alumni', name: 'A', role_title: 'M', grade: 'hidden'},
  {member_type: 'student', name: '   ', grade: '0'}, {member_type: 'student', grade: 2147483648},
  {member_type: 'student', grade: '1.2'}, {member_type: 'other', role_title: 5},
].map(input => ({input, output: validateSignupFieldValues(requirement.fields, input)}));
const data = {definition:{signup_fields: declaration, user_data:{columns}}, seen,
  fields:requirement.fields, missing:requirement.missingRequired, optional:requirement.optionalUnfilled, records};
writeFileSync(new URL('signup_samples.hpp', import.meta.url),
  '// Domain: signup-fields\n// Generated with signup_samples.mjs\n#pragma once\ninline constexpr char signup_samples[] = R"signup(' +
  JSON.stringify(data, null, 2) + ')signup";\n');
