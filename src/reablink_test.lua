-- Tests the plug-in inside REAPER. Run it with run-reaper-tests.sh, which starts a throwaway REAPER.
-- The tests whose names begin with "network" turn Link on, which reaches all Link programs in the network. So they run
-- only when the filter names them. They come in pairs, each in a REAPER of its own: --filter '^network' --each --jobs 2

local result_path = os.getenv("REAPER_TEST_RESULT")
local filter = os.getenv("REAPER_TEST_FILTER") or ""

local NETWORK_TEMPO = 137
local tests = {}

local function near(value, expected, tolerance, what)
  if math.abs(value - expected) > tolerance then
    error(("%s is %s instead of %s"):format(what, value, expected), 2)
  end
end

local function wait_for(what, condition, seconds)
  local deadline = reaper.time_precise() + seconds
  while not condition() do
    if reaper.time_precise() > deadline then error("no " .. what, 2) end
    coroutine.yield()
  end
end

local function sleep(seconds)
  local deadline = reaper.time_precise() + seconds
  while reaper.time_precise() < deadline do coroutine.yield() end
end

-- The plug-in registers them only when it has started.
function tests.functions_exist()
  for _, name in ipairs({"GetEnabled", "SetEnabled", "GetTempo", "SetTempo", "GetBeatAtTime", "GetNumPeers"}) do
    assert(reaper.APIExists("Blink_" .. name), "there is no Blink_" .. name)
  end
  assert(not reaper.Blink_GetEnabled(), "Link is on at the start")
end

function tests.tempo_is_kept_and_limited()
  reaper.Blink_SetQuantum(4)
  for _, case in ipairs({{93.5, 93.5}, {5000, 999}, {1, 20}}) do
    reaper.Blink_SetTempo(case[1])
    wait_for("tempo " .. case[2], function() return math.abs(reaper.Blink_GetTempo() - case[2]) < 0.001 end, 2)
  end
end

function tests.numbers_out_of_range_change_nothing()
  reaper.Blink_SetTempo(100)
  for _, number in ipairs({0 / 0, math.huge, -math.huge, 1e300}) do reaper.Blink_SetTempo(number) end
  sleep(0.1)
  near(reaper.Blink_GetTempo(), 100, 0.001, "the tempo")
end

function tests.beats_follow_the_clock()
  reaper.Blink_SetTempo(120)
  sleep(0.1)
  local now = reaper.Blink_GetClockNow()
  local beats = reaper.Blink_GetBeatAtTime(now + 1, 4) - reaper.Blink_GetBeatAtTime(now, 4)
  near(beats, 2, 0.001, "the number of beats in a second")
  local start = reaper.time_precise()
  sleep(0.5)
  near(reaper.Blink_GetClockNow() - now, reaper.time_precise() - start, 0.05, "the time on Link's clock")
end

local function join()
  reaper.Blink_SetEnabled(true)
  wait_for("other REAPER in the network", function() return reaper.Blink_GetNumPeers() > 0 end, 20)
end

function tests.network_1_sends_a_tempo()
  join()
  sleep(1)
  reaper.Blink_SetTempo(NETWORK_TEMPO)
  sleep(5) -- so that the other one can receive it
end

function tests.network_2_receives_a_tempo()
  join()
  wait_for("tempo of the other REAPER", function()
    return math.abs(reaper.Blink_GetTempo() - NETWORK_TEMPO) < 0.01
  end, 10)
end

-- Runner ------------------------------------------------------------------------------------------

local function write(text)
  local file = assert(io.open(result_path, "w"))
  file:write(text)
  file:close()
end

local names = {}
for name in pairs(tests) do
  if name:find(filter) and (filter:find("network") or not name:find("^network")) then names[#names + 1] = name end
end
table.sort(names)
if os.getenv("REAPER_TEST_LIST") == "1" then return write(table.concat(names, "\n")) end

local results = {}
local runner = coroutine.create(function()
  for _, name in ipairs(names) do
    local test = coroutine.create(tests[name])
    local ok, message = true, nil
    while ok and coroutine.status(test) ~= "dead" do
      ok, message = coroutine.resume(test)
      if ok and coroutine.status(test) ~= "dead" then coroutine.yield() end
    end
    results[#results + 1] = ok and "PASS " .. name or ("FAIL %s: %s"):format(name, message)
  end
end)

local function run()
  local ok, message = coroutine.resume(runner)
  if not ok then results[#results + 1] = "FAIL runner: " .. message end
  if coroutine.status(runner) == "dead" then return write(table.concat(results, "\n") .. "\n") end
  reaper.defer(run)
end
run()
