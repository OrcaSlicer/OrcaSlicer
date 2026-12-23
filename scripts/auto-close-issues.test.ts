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

interface Case {
  labels?: string[];
  // [who wrote it, days ago, text], oldest first
  comments: ["bot" | "person", number, string][];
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
  const comments = issue.comments.map(([who, days, body], i) => ({
    id: i, body, created_at: daysAgo(days), user: { type: who === "bot" ? "Bot" : "User", id: who === "bot" ? 99 : AUTHOR },
  }));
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
    if (path.endsWith("/reactions")) return Response.json(issue.thumbsDown ? [{ user: { id: AUTHOR }, content: "-1" }] : []);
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
  expect(closed?.comment).toContain("nobody replied within 7 days");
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
