# SaveAttention

## Intro

### English

You turn on notifications for delivery updates. The deals come with them. On vacation, work and personal chats still land in the same account, but you only want to hear from a few people. Every buzz makes you check.

**SaveAttention** uses Bluetooth and Apple's ANCS to show only the iPhone notifications you choose on your **M5Stack StopWatch**.

### 简体中文

你开着通知是为了收配送提醒，广告也跟着来了。休假时，工作和生活的消息还进同一个账号，这几天你只想听到几个人的消息。手机每响一次，你就得停下来看看。

**SaveAttention** 通过蓝牙和 iPhone 的 ANCS 把符合规则的通知显示在 **M5Stack StopWatch** 上，把注意力留给你关心的人和消息。

## How to use

### English

Connect the watch by USB. Open this project in OpenClaw with [`AGENTS.md`](AGENTS.md) and run `/skill save-my-attention`. Pair with **Harold's Stopwatch** in iPhone Bluetooth settings after flashing.

- Short press **G2** for the next older message or **G1** for the next newer one. Long press **G1** to mark ✔ or **G2** to mark ✖. Long press both together to reset pairing.
- Reconnect by USB and run the skill again to use those marks to refine your rules.

### 简体中文

用 USB 连上手表，把项目和 [`AGENTS.md`](AGENTS.md) 交给 OpenClaw，再运行 `/skill save-my-attention`。烧录后，在 iPhone 蓝牙里配对 **Harold's Stopwatch**。

- 短按 **G2** 看旧一条，短按 **G1** 看新一条。长按 **G1** 打 ✔，长按 **G2** 打 ✖。同时长按两键重置配对。
- 下次 USB 连线时再次运行技能，就能读出标记并调整规则。
