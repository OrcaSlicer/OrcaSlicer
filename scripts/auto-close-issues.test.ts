// Runs auto-close-issues.ts on made-up issues, against a stand-in for GitHub's API that records what it closes.

import { afterEach, beforeEach, expect, spyOn, test } from "bun:test";
import { autoCloseIssues } from "./auto-close-issues";

const NOT_REPRODUCED = "Not on the nightly.\n\n<!-- orcamon:not_reproduced -->\nThis issue will be closed automatically";
const NEEDS_INFO = "Please attach the project.\n\n<!-- orcamon:needs_info -->\nThis issue will be closed automatically";
const OTHER_RESULT = "It happens here too.\n\n<!-- orcamon:result -->";
const DUPLICATE = "Found 1 possible duplicate issue:\n\n1. https://github.com/OrcaSlicer/OrcaSlicer/issues/7";

const CANT_REPRODUCE = "bot_cant_reproduce";
const NEED_INFO = "Need more information";

const AUTHOR = 1;
const SOMEONE_ELSE = 2;
const ORCAMON = 99;
const OTHER_BOT = 98;

// What happened to a comment afterwards: a reaction (orcamon's unless `by` names another account), and an edit.
interface Later {
  reaction?: "eyes" | "rocket";
  by?: number;
  reactedDaysAgo?: number;
  editedDaysAgo?: number;
}

interface Case {
  labels?: string[];
  // [who wrote it ("person" is the issue's author), days ago, text, what happened to it later], oldest first
  comments: ["bot" | "person" | "other", number, string, Later?][];
  thumbsDown?: boolean; // the author's, on every comment
  editedDaysAgo?: number;
  reopenedDaysAgo?: number;
  graphqlFails?: boolean;
}

const daysAgo = (days: number) => new Date(Date.now() - days * 86_400_000).toISOString();

const realFetch = globalThis.fetch;
const realEnv = { ...process.env };

beforeEach(() => {
  process.env.GITHUB_TOKEN = "made-up";
  delete process.env.DRY_RUN;
  for (const method of ["log", "error"] as const) {
    spyOn(console, method).mockImplementation(() => {});
  }
});

afterEach(() => {
  globalThis.fetch = realFetch;
  process.env = { ...realEnv };
});

// Runs the script on one issue. Returns what it was closed with, or null when it stayed open.
async function run(issue: Case): Promise<{ state_reason: string; comment: string } | null> {
  const comments = issue.comments.map(([who, days, body, later], i) => ({
    id: i, body, created_at: daysAgo(days), updated_at: daysAgo(later?.editedDaysAgo ?? days),
    user: { type: who === "bot" ? "Bot" : "User", id: { bot: ORCAMON, person: AUTHOR, other: SOMEONE_ELSE }[who] },
  }));
  const reactions = (id: number) => {
    const [, days, , later] = issue.comments[id];
    return [
      ...(issue.thumbsDown ? [{ user: { id: AUTHOR }, content: "-1", created_at: daysAgo(days) }] : []),
      ...(later?.reaction
        ? [{ user: { id: later.by ?? ORCAMON }, content: later.reaction, created_at: daysAgo(later.reactedDaysAgo ?? days) }]
        : []),
    ];
  };
  const writes: Record<string, any> = {};
  globalThis.fetch = (async (url: string, init: { method: string; body?: string }) => {
    const { pathname, searchParams } = new URL(url);
    const path = pathname.replace("/repos/OrcaSlicer/OrcaSlicer", "");
    const firstPage = (items: unknown[]) => Response.json(searchParams.get("page") === "1" ? items : []);
    if (path === "/graphql") {
      if (issue.graphqlFails) return Response.json({ data: { repository: { issue: null } }, errors: [{ message: "x" }] });
      return Response.json({ data: { repository: { issue: {
        lastEditedAt: issue.editedDaysAgo === undefined ? null : daysAgo(issue.editedDaysAgo),
        timelineItems: { nodes: issue.reopenedDaysAgo === undefined ? [] : [{ createdAt: daysAgo(issue.reopenedDaysAgo) }] },
      } } } });
    }
    if (init.method !== "GET") {
      writes[`${init.method} ${path}`] = JSON.parse(init.body!);
      return Response.json({});
    }
    if (path === "/issues") {
      return firstPage([{ number: 5, title: "x", user: { id: AUTHOR }, created_at: daysAgo(60), comments: comments.length,
        labels: (issue.labels ?? []).map(name => ({ name })) }]);
    }
    if (path === "/issues/5/comments") return firstPage(comments);
    const reacted = path.match(/^\/issues\/comments\/(\d+)\/reactions$/);
    if (reacted) return Response.json(reactions(Number(reacted[1])));
    throw new Error(`unexpected request: ${init.method} ${url}`);
  }) as unknown as typeof fetch;

  await autoCloseIssues();
  const closed = writes["PATCH /issues/5"];
  expect(Object.keys(writes)).toHaveLength(closed ? 2 : 0);
  return closed ? { state_reason: closed.state_reason, comment: writes["POST /issues/5/comments"].body } : null;
}

const waiting: Case = { labels: [NEED_INFO], comments: [["bot", 8, NEEDS_INFO]] };
const notReproduced: Case = { labels: [CANT_REPRODUCE], comments: [["bot", 4, NOT_REPRODUCED]] };

test("closes an issue that didn't answer orcamon for 7 days", async () => {
  const closed = await run(waiting);
  expect(closed?.state_reason).toBe("not_planned");
  expect(closed?.comment).toContain("it didn't arrive within 7 days");
});

// orcamon's gate read the comment and found nothing to act on.
const nothing: Later = { reaction: "eyes" };

test("closes an issue whose author replied to orcamon, but with nothing it could act on", async () => {
  const closed = await run({
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 15, "Thanks!", nothing], ["person", 8, "Still broken", nothing]],
  });
  expect(closed?.comment).toContain("it didn't arrive within 7 days");
});

test("closes an issue orcamon could not reproduce after 3 days", async () => {
  const closed = await run(notReproduced);
  expect(closed?.state_reason).toBe("not_planned");
  expect(closed?.comment).toContain("could not reproduce it");
});

test("closes a duplicate after 3 days, before anything orcamon found", async () => {
  expect((await run({ ...waiting, comments: [["bot", 8, NEEDS_INFO], ["bot", 4, DUPLICATE]] }))?.state_reason).toBe("duplicate");
});

const staysOpen: Record<string, Case> = {
  "orcamon asked less than 7 days ago": { ...waiting, comments: [["bot", 6, NEEDS_INFO]] },
  "orcamon could not reproduce it less than 3 days ago": { ...notReproduced, comments: [["bot", 2, NOT_REPRODUCED]] },
  "someone replied": { ...waiting, comments: [["bot", 8, NEEDS_INFO], ["person", 7.5, "Here it is"]] },
  "the author objected with 👎": { ...waiting, thumbsDown: true },
  "the author objected with 👎, and replied with nothing": {
    ...waiting, thumbsDown: true, comments: [["bot", 20, NEEDS_INFO], ["person", 8, "No.", nothing]],
  },
  "the author announced the file less than 7 days ago": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 6, "I'll upload it tonight", nothing]],
  },
  "orcamon started a run on the author's reply": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 10, "Here it is", { reaction: "rocket" }]],
  },
  "the author added to the reply after orcamon read it": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 10, "Soon. Edit: here it is", { ...nothing, reactedDaysAgo: 10, editedDaysAgo: 9 }]],
  },
  "the 👀 on the author's reply is the author's own": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 10, "Here it is", { ...nothing, by: AUTHOR }]],
  },
  "the 👀 on the author's reply is another bot's": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 10, "Here it is", { ...nothing, by: OTHER_BOT }]],
  },
  "someone else replied, after the author's reply with nothing": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 10, "Thanks!", nothing], ["other", 9, "Same here, file attached"]],
  },
  "someone else's reply has orcamon's 👀": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["other", 10, "Same here", nothing]],
  },
  "the author replied to a result orcamon could not reproduce, whatever orcamon found in it": {
    ...notReproduced, comments: [["bot", 10, NOT_REPRODUCED], ["person", 9, "It does happen", nothing]],
  },
  "the issue was edited since": { ...waiting, editedDaysAgo: 5 },
  "the issue was edited since orcamon could not reproduce it": { ...notReproduced, editedDaysAgo: 3.5 },
  "a maintainer reopened it": { ...waiting, reopenedDaysAgo: 0.5 },
  "a maintainer took the label off": { ...waiting, labels: [] },
  "a maintainer, not orcamon, asked for information": { labels: [NEED_INFO], comments: [["person", 30, "Which version?"]] },
  "a person pasted orcamon's mark": { ...waiting, comments: [["person", 8, NEEDS_INFO]] },
  "a forged mark comes before orcamon's own": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["bot", 8, `<!-- orcamon:needs_info -->\n${OTHER_RESULT}`]],
  },
  "a forged mark comes after orcamon's own": {
    ...waiting, comments: [["bot", 20, NEEDS_INFO], ["bot", 8, `${OTHER_RESULT}\n<!-- orcamon:needs_info -->`]],
  },
  "orcamon reproduced it later": {
    labels: [NEED_INFO, CANT_REPRODUCE],
    comments: [["bot", 20, NOT_REPRODUCED], ["bot", 15, NEEDS_INFO], ["bot", 10, OTHER_RESULT]],
  },
  "orcamon asked again later": { ...waiting, comments: [["bot", 20, NEEDS_INFO], ["person", 10, "Done"], ["bot", 5, NEEDS_INFO]] },
  "the wait of an older result is over, but not the latest one's": {
    labels: [NEED_INFO, CANT_REPRODUCE], comments: [["bot", 20, NOT_REPRODUCED], ["bot", 4, NEEDS_INFO]],
  },
  "GitHub can't say whether it was edited": { ...waiting, graphqlFails: true },
};

for (const [why, issue] of Object.entries(staysOpen)) {
  test(`stays open when ${why}`, async () => expect(await run(issue)).toBeNull());
}

test("edits before orcamon's comment and other bots' comments after it don't keep an issue open", async () => {
  expect(await run({ ...waiting, editedDaysAgo: 9, reopenedDaysAgo: 9, comments: [["bot", 8, NEEDS_INFO], ["bot", 7.5, "Hi"]] })).not.toBeNull();
});

test("a dry run closes nothing", async () => {
  process.env.DRY_RUN = "true";
  expect(await run(waiting)).toBeNull();
  expect(console.log).toHaveBeenCalledWith("[DRY RUN] Would close #5 as waiting for information orcamon asked for");
});
