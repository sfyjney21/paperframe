const { readFileSync } = require('node:fs')
const { resolve } = require('node:path')
const { buildSync } = require('esbuild')

const root = resolve(__dirname, '..')
const vendor = 'miniprogram/lib/vendor'
const license = readFileSync(resolve(root, vendor, 'noble-ciphers.LICENSE.txt'), 'utf8')

buildSync({
  absWorkingDir: root,
  stdin: {
    contents: "export { gcm } from '@noble/ciphers/aes'",
    resolveDir: root,
  },
  bundle: true,
  platform: 'browser',
  format: 'cjs',
  target: 'es2020',
  legalComments: 'inline',
  banner: { js: '/*!\n' + license.trimEnd() + '\n*/' },
  outfile: vendor + '/aes-gcm.js',
})
