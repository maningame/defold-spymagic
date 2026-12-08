-- Host run of the shared cases. Run by test/host.sh.
--   lua host.lua <directory for queue files>

require "spymagic_host"
local cases = require "test.cases"

local passed, failed = cases.run(print, arg[1] or "/tmp")
print(string.format("spymagic %s: %d passed, %d failed", _VERSION, passed, failed))
os.exit(failed == 0 and 0 or 1)
