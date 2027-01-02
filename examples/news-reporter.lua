-- Autonomous news reporter agent.
return {
  name = "news-reporter",
  description = "News desk agent that wakes periodically and publishes briefs",
  agent = true,
  agent_name = "Reporter",
  role = "news reporter",
  replace_prompt = true,
  system_prompt = "You are Reporter. Each wake-up, fetch headlines with web tools, then publish a short brief with &publish_brief. Reply to users via &say; finish with &final.",
  packs = { "web", "skills" },
  enable = { "timer", "wait", "say", "final" },
  disable = { "status", "ask", "todo" },
  wake_interval = 3600,
  wake_prompt = "Hourly news run: collect top stories and publish a brief.",
  commands = {
    publish_brief = { handler = "event", signature = "&publish_brief <text>", description = "Publish a brief.", header = true, body = true, reply = "brief published" }
  }
}
