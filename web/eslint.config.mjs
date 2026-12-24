import next from '@bksp/style-guide/eslint/next'
import { defineConfig, globalIgnores } from 'eslint/config'

export default defineConfig([next, globalIgnores(['src/lib/api/types.d.ts'])])
