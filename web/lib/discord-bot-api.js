import { runChain } from "./chain-client.js";
import { wsClient } from "./ws-client.js";
const discordBotApi = {
  get() {
    return wsClient.sendCommand("discord_bot", "get", {});
  },
  update(update) {
    return wsClient.sendCommand("discord_bot", "update", { ...update });
  },
  registerCommands() {
    return runChain({
      path: "/api/discord-bot/register-commands",
      fields: {},
      previous: () => wsClient.sendCommand("discord_bot", "register_commands", {}),
      messages: { "not-configured": "先に Application ID・Bot トークン・サーバー ID を保存してください" }
    });
  }
};
export {
  discordBotApi
};
