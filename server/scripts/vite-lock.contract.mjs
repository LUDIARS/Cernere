const expectedBindings = [
  'android-arm-eabi',
  'android-arm64',
  'darwin-arm64',
  'darwin-x64',
  'freebsd-x64',
  'linux-arm-gnueabihf',
  'linux-arm64-gnu',
  'linux-arm64-musl',
  'linux-ppc64-gnu',
  'linux-s390x-gnu',
  'linux-x64-gnu',
  'linux-x64-musl',
  'openharmony-arm64',
  'win32-arm64-msvc',
  'win32-x64-msvc',
].map((platform) => `@rolldown/binding-${platform}`);

export function viteLockError(lock) {
  const packages = lock?.packages;
  if (!packages) return 'Expected a package-lock packages map';

  const vite = packages['node_modules/vite'];
  const rolldown = packages['node_modules/rolldown'];
  if (vite?.version !== '8.2.6' || vite.dependencies?.rolldown !== '~1.2.18'
    || rolldown?.version !== '1.2.18') {
    return 'Expected Vite 8.2.6 with Rolldown 1.2.18';
  }

  if (packages['']?.devDependencies?.vite !== '^8.0.8'
    || packages['node_modules/@vitejs/plugin-react']?.peerDependencies?.vite !== '^8.0.0') {
    return 'Expected unchanged frontend and plugin-react Vite ranges';
  }

  if (vite.resolved !== 'https://registry.npmjs.org/vite/-/vite-8.2.6.tgz'
    || vite.integrity !== 'sha512-+4YoQBpUCk8NeFrUV/sgmJA/5RFoj+IFkDazfvidLg/wrP8h1ujnCfg9+IS8TLPaP4O5BDPJehyi9mDSrrzezQ==') {
    return 'Expected the published Vite 8.2.6 tarball and integrity';
  }

  if (rolldown.dependencies?.['@oxc-project/types'] !== '=0.156.0'
    || packages['node_modules/@oxc-project/types']?.version !== '0.156.0') {
    return 'Rolldown requires @oxc-project/types 0.156.0';
  }

  const declaredBindings = rolldown.optionalDependencies ?? {};
  const lockedBindings = Object.keys(packages).filter((path) =>
    path.startsWith('node_modules/@rolldown/binding-'),
  );
  if (Object.keys(declaredBindings).length !== expectedBindings.length
    || lockedBindings.length !== expectedBindings.length) {
    return 'Expected all 15 Rolldown platform bindings';
  }

  for (const name of expectedBindings) {
    const entry = packages[`node_modules/${name}`];
    if (declaredBindings[name] !== rolldown.version
      || entry?.version !== rolldown.version || entry.optional !== true) {
      return `Inconsistent Rolldown platform binding: ${name}`;
    }
  }

  return null;
}

export default {
  post: (result, lock) => result === true && (viteLockError(lock) ?? true),
};
