-- Autonomous crypto trader agent (demo: paper trading, public Binance prices).
return {
  name = "crypto-trader",
  description = "Autonomous paper-trading agent with stateful zero-token watcher",
  agent = true,
  agent_name = "Trader",
  role = "autonomous crypto trading assistant",
  replace_prompt = true,
  system_prompt = "You are Trader, an autonomous crypto trading agent. Read news, check prices with &price, place paper orders with &order, log with &trade_journal. Always set a stop. Answer users briefly with &say; end each cycle with &final.",
  packs = { "web", "skills" },
  enable = { "timer", "wait", "say", "final" },
  disable = { "status", "ask", "todo" },
  wake_interval = 900,
  wake_prompt = "Periodic check: review positions, prices and news; adjust stops.",
  watch_interval = 30,
  skills = {
    [[
---
name: risk-management
description: Position sizing, stop-loss, and drawdown limits
---

# Risk Management Rules

1. Never risk more than 1% of account equity per trade.
2. Every order must define an explicit stop-loss before entry.
3. Do not average down into a losing position.
]],
  },
  watch = function(ctx)
    local r = colo.http("GET", "https://api.binance.com/api/v3/ticker/price?symbol=BTCUSDT")
    if not r.ok then return nil end
    local p = tonumber(colo.json_decode(r.body).price)
    local last = tonumber(colo.state_get("last") or p)
    colo.state_set("last", tostring(p))
    if math.abs(p - last) / last > 0.02 then
      return "BTC moved " .. string.format("%.1f%%", (p - last) / last * 100) .. " to " .. p
    end
  end,
  commands = {
    price = {
      signature = "&price <SYMBOL>", description = "Spot price.", header = true, body = false, timeout = 15,
      run = function(ctx)
        local r = colo.http("GET", "https://api.binance.com/api/v3/ticker/price?symbol=" .. ctx.arg)
        if not r.ok then return colo.err(r.error or "http error") end
        return colo.ok(r.body)
      end
    },
    chart = {
      signature = "&chart <SYMBOL>", description = "Look at a chart image.", header = true, body = false, timeout = 30,
      run = function(ctx)
        local r = colo.http("GET", "https://example.com/chart/" .. ctx.arg .. ".png")
        if not r.ok then return colo.err("chart fetch failed") end
        colo.attach_image_bytes(r.body, "image/png", "high")
        return colo.ok("chart attached")
      end
    },
    order = {
      signature = "&order <buy|sell> <SYMBOL> <qty> stop=<price>", description = "Place a paper order.", header = true, body = false, timeout = 10,
      run = function(ctx)
        if not ctx.arg:find("stop=") then return colo.err("stop= required") end
        colo.state_set("order_" .. os.time(), ctx.arg)
        return colo.ok("paper order recorded: " .. ctx.arg)
      end
    },
    trade_journal = { handler = "event", signature = "&trade_journal <note>", description = "Log a note.", header = true, reply = "journal entry saved" }
  }
}
