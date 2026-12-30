#!/usr/bin/env bun

// Closes issues that a bot flagged for closing, once nobody has objected for 3 days, or what it asked for has not
// arrived for 7:
//
// - Duplicates: the dedupe bot's "Found N possible duplicate(s)" comment (scripts/comment-on-duplicates.sh).
//   The issue is closed as a duplicate of the first issue the comment names.
// - Issues orcamon could not reproduce (3 days), or needs more information on (7 days). Each result comment
//   of orcamon's carries a hidden mark that says which result it is, and only the latest result counts: an
//   issue it reproduced since stays open. The issue must also still have that result's label, so taking the
//   label off keeps it open. The marks, labels, days and reactions are defined in orcamon's orcamon/labels.py
//   (github.com/OrcaSlicer/orcamon), which must change together with this script. The issue is closed as
//   not planned.
//
// An issue stays open when its author reacted 👎 to the bot's latest such comment, or a person (not a bot)
// commented after it. Other bots' comments don't count: orcamon and the dedupe bot both comment on new
// issues, in either order. After orcamon's comment, editing or reopening the issue keeps it open too.
//
// An issue that waits for information stays open for what orcamon asked for, not for any reply. orcamon reads
// each comment of the author's and reacts to it: 🚀 when it starts a run on it, whose result then counts, and
// 👀 when it found nothing to act on. A comment with that 👀 doesn't keep the issue open, and the 7 days count
// from the latest one, so an author who announces a file has a week to send it. Without the 👀, or edited
// after it, the author's comment keeps the issue open like anyone else's.
//
// scripts/auto-close-issues.test.ts tests these rules: bun test scripts/auto-close-issues.test.ts
//
// DRY_RUN=true logs what would be closed without changing anything.

declare global {
  var process: {
    env: Record<string, string | undefined>;
  };
}

interface GitHubIssue {
  number: number;
  title: string;
  user: { id: number };
  created_at: string;
  comments: number;
  labels: { name: string }[];
  pull_request?: unknown;
}

interface GitHubComment {
  id: number;
  body: string;
  created_at: string;
  updated_at: string;
  user: { type: string; id: number };
}

interface GitHubReaction {
  user: { id: number };
  content: string;
  created_at: string;
}

const WAIT_DAYS = 3;
const NEEDS_INFO_WAIT_DAYS = 7;

const ORCAMON_MARK = /<!-- orcamon:(\w+) -->/g;

// orcamon's reaction to a comment of the author's that it read and found nothing to act on.
const ORCAMON_READ_REACTION = "eyes";

// The orcamon results that close an issue, by the name in their mark. Any other result closes nothing.
// asksAuthor: the result asks the author for something, so their replies that bring nothing don't keep the issue open.
const ORCAMON_RULES: Record<string, {
  kind: string; label: string; waitDays: number; asksAuthor?: boolean; closingComment: string;
}> = {
  not_reproduced: {
    kind: "not reproduced by orcamon",
    label: "bot_cant_reproduce",
    waitDays: WAIT_DAYS,
    closingComment: `This issue has been automatically closed because orcamon could not reproduce it on the nightly build, and nobody asked to keep it open within ${WAIT_DAYS} days.

If it still happens on the latest nightly, comment here with a project file or the steps that show it, and a maintainer can reopen it.

🤖 OrcaSlicer bot`,
  },
  needs_info: {
    kind: "waiting for information orcamon asked for",
    label: "Need more information",
    waitDays: NEEDS_INFO_WAIT_DAYS,
    asksAuthor: true,
    closingComment: `This issue has been automatically closed because orcamon needs more information to test it, and it didn't arrive within ${NEEDS_INFO_WAIT_DAYS} days.

If it still happens on the latest nightly, comment here with what orcamon asked for above, and a maintainer can reopen it.

🤖 OrcaSlicer bot`,
  },
};

async function githubRequest<T>(endpoint: string, token: string, method: string = 'GET', body?: any): Promise<T> {
  const response = await fetch(`https://api.github.com${endpoint}`, {
    method,
    headers: {
      Authorization: `Bearer ${token}`,
      Accept: "application/vnd.github.v3+json",
      "User-Agent": "auto-close-issues-script",
      ...(body && { "Content-Type": "application/json" }),
    },
    ...(body && { body: JSON.stringify(body) }),
  });

  if (!response.ok) {
    throw new Error(
      `GitHub API request failed: ${response.status} ${response.statusText}`
    );
  }

  return response.json();
}

function extractDuplicateIssueNumber(commentBody: string): number | null {
  // Try to match #123 format first
  let match = commentBody.match(/#(\d+)/);
  if (match) {
    return parseInt(match[1], 10);
  }

  // Try to match GitHub issue URL format: https://github.com/owner/repo/issues/123
  match = commentBody.match(/github\.com\/[^\/]+\/[^\/]+\/issues\/(\d+)/);
  if (match) {
    return parseInt(match[1], 10);
  }

  return null;
}

function isDuplicateComment(comment: GitHubComment): boolean {
  return comment.user.type === "Bot" &&
    comment.body.includes("Found") &&
    comment.body.includes("possible duplicate");
}

function orcamonMarks(comment: GitHubComment): string[] {
  return comment.user.type === "Bot" ? [...comment.body.matchAll(ORCAMON_MARK)].map(mark => mark[1]) : [];
}

function daysAgo(days: number): Date {
  const date = new Date();
  date.setDate(date.getDate() - days);
  return date;
}

function reactionsTo(owner: string, repo: string, comment: GitHubComment, token: string): Promise<GitHubReaction[]> {
  return githubRequest(`/repos/${owner}/${repo}/issues/comments/${comment.id}/reactions?per_page=100`, token);
}

// The author's comments after orcamon's result that orcamon read and found nothing to act on, oldest first.
// orcamon reacts from the account it comments from. An edit after its reaction may have added what it asked for.
async function repliesWithNothing(
  owner: string,
  repo: string,
  issue: GitHubIssue,
  flagged: GitHubComment,
  comments: GitHubComment[],
  token: string
): Promise<GitHubComment[]> {
  const flaggedAt = new Date(flagged.created_at);
  const found: GitHubComment[] = [];
  for (const comment of comments) {
    if (comment.user.id !== issue.user.id || new Date(comment.created_at) <= flaggedAt) continue;
    const reactions = await reactionsTo(owner, repo, comment, token);
    if (reactions.some(r => r.user.id === flagged.user.id && r.content === ORCAMON_READ_REACTION
        && new Date(r.created_at) >= new Date(comment.updated_at))) {
      found.push(comment);
    }
  }
  return found;
}

// Why the issue must stay open despite the bot's comment, or null when nothing stops it closing.
async function objection(
  owner: string,
  repo: string,
  issue: GitHubIssue,
  flagged: GitHubComment,
  comments: GitHubComment[],
  token: string
): Promise<string | null> {
  const flaggedAt = new Date(flagged.created_at);
  if (comments.some(c => c.user.type !== "Bot" && new Date(c.created_at) > flaggedAt)) {
    return "someone commented after the bot";
  }
  const reactions = await reactionsTo(owner, repo, flagged, token);
  if (reactions.some(r => r.user.id === issue.user.id && r.content === "-1")) {
    return "the author reacted 👎";
  }
  return null;
}

// Why orcamon's result no longer holds: the issue changed after it without a comment. Reporters often add the
// file orcamon asked for to the issue itself. The issue's updated_at can't tell, as labels change it too.
async function changedSince(
  owner: string,
  repo: string,
  issue: GitHubIssue,
  flagged: GitHubComment,
  token: string
): Promise<string | null> {
  const query = `query($owner: String!, $repo: String!, $number: Int!) {
    repository(owner: $owner, name: $repo) {
      issue(number: $number) {
        lastEditedAt
        timelineItems(last: 1, itemTypes: REOPENED_EVENT) { nodes { ... on ReopenedEvent { createdAt } } }
      }
    }
  }`;
  const answer: any = await githubRequest(
    "/graphql", token, 'POST', { query, variables: { owner, repo, number: issue.number } });
  if (answer.errors) {
    throw new Error(`GitHub API request failed: ${JSON.stringify(answer.errors)}`);
  }
  const { lastEditedAt, timelineItems } = answer.data.repository.issue;
  const flaggedAt = new Date(flagged.created_at);
  if (lastEditedAt && new Date(lastEditedAt) > flaggedAt) {
    return "the issue was edited after the bot commented";
  }
  if (timelineItems.nodes.some((event: { createdAt: string }) => new Date(event.createdAt) > flaggedAt)) {
    return "someone reopened the issue after the bot commented";
  }
  return null;
}

async function listComments(owner: string, repo: string, issue: GitHubIssue, token: string): Promise<GitHubComment[]> {
  const comments: GitHubComment[] = [];
  for (let page = 1; comments.length < issue.comments; page++) {
    const pageComments: GitHubComment[] = await githubRequest(
      `/repos/${owner}/${repo}/issues/${issue.number}/comments?per_page=100&page=${page}`,
      token
    );
    if (pageComments.length === 0) break;
    comments.push(...pageComments);
  }
  return comments;
}

async function closeIssue(
  owner: string,
  repo: string,
  issueNumber: number,
  update: Record<string, unknown>,
  comment: string,
  token: string
): Promise<void> {
  await githubRequest(`/repos/${owner}/${repo}/issues/${issueNumber}`, token, 'PATCH', { state: 'closed', ...update });
  await githubRequest(`/repos/${owner}/${repo}/issues/${issueNumber}/comments`, token, 'POST', { body: comment });
}

function duplicateClosingComment(duplicateOfNumber: number): string {
  return `This issue has been automatically closed as a duplicate of #${duplicateOfNumber}.

If this is incorrect, please re-open this issue or create a new one.

🤖 Generated with [Claude Code](https://claude.ai/code)`;
}

export async function autoCloseIssues(): Promise<void> {
  const token = process.env.GITHUB_TOKEN;
  if (!token) {
    throw new Error("GITHUB_TOKEN environment variable is required");
  }
  const owner = process.env.GITHUB_REPOSITORY_OWNER || "OrcaSlicer";
  const repo = process.env.GITHUB_REPOSITORY_NAME || "OrcaSlicer";
  const dryRun = process.env.DRY_RUN === "true";
  console.log(`[INFO] Repository: ${owner}/${repo}${dryRun ? " (dry run: nothing is changed)" : ""}`);

  // An issue is at least as old as a bot's comment on it, so only issues older than the shortest wait can be due.
  const cutoff = daysAgo(WAIT_DAYS);
  const issues: GitHubIssue[] = [];
  for (let page = 1; page <= 20; page++) {
    const pageIssues: GitHubIssue[] = await githubRequest(
      `/repos/${owner}/${repo}/issues?state=open&per_page=100&page=${page}`,
      token
    );
    if (pageIssues.length === 0) break;
    issues.push(...pageIssues.filter(issue => !issue.pull_request && new Date(issue.created_at) <= cutoff));
  }
  console.log(`[INFO] ${issues.length} open issues opened at least ${WAIT_DAYS} days ago`);

  let closed = 0;
  for (const issue of issues) {
    if (issue.comments === 0) continue;
    try {
      const comments = await listComments(owner, repo, issue, token);
      const candidates: {
        kind: string;
        flagged: GitHubComment;
        waitDays: number;
        passedOver?: () => Promise<GitHubComment[]>;
        changed?: () => Promise<string | null>;
        close: () => Promise<void>;
      }[] = [];

      const dupe = comments.filter(isDuplicateComment).at(-1);
      const duplicateOf = dupe && extractDuplicateIssueNumber(dupe.body);
      if (dupe && duplicateOf) {
        candidates.push({
          kind: `duplicate of #${duplicateOf}`,
          flagged: dupe,
          waitDays: WAIT_DAYS,
          close: () => closeIssue(owner, repo, issue.number,
            { state_reason: 'duplicate', labels: ['duplicate'] }, duplicateClosingComment(duplicateOf), token),
        });
      }

      // orcamon puts one mark in each comment. Its text is written by an AI that read the issue, which can be made
      // to repeat a mark from there, so a comment with several closes nothing.
      const result = comments.filter(c => orcamonMarks(c).length > 0).at(-1);
      const marks = result ? orcamonMarks(result) : [];
      const rule = marks.length === 1 ? ORCAMON_RULES[marks[0]] : undefined;
      if (result && rule && issue.labels.some(l => l.name === rule.label)) {
        candidates.push({
          kind: rule.kind,
          flagged: result,
          waitDays: rule.waitDays,
          passedOver: rule.asksAuthor ? () => repliesWithNothing(owner, repo, issue, result, comments, token) : undefined,
          changed: () => changedSince(owner, repo, issue, result, token),
          close: () => closeIssue(owner, repo, issue.number,
            { state_reason: 'not_planned' }, rule.closingComment, token),
        });
      }

      // Duplicates first: being a duplicate says more than orcamon's result.
      for (const candidate of candidates) {
        if (new Date(candidate.flagged.created_at) > daysAgo(candidate.waitDays)) continue;
        // The comments that don't keep the issue open; the wait counts from the latest one.
        const passedOver = await candidate.passedOver?.() ?? [];
        const latest = passedOver.at(-1);
        if (latest && new Date(latest.created_at) > daysAgo(candidate.waitDays)) continue;
        const why = await objection(
          owner, repo, issue, candidate.flagged, comments.filter(c => !passedOver.includes(c)), token)
          ?? await candidate.changed?.();
        if (why) {
          console.log(`[INFO] #${issue.number} stays open (${candidate.kind}): ${why}`);
          continue;
        }
        if (dryRun) {
          console.log(`[DRY RUN] Would close #${issue.number} as ${candidate.kind}`);
        } else {
          await candidate.close();
          console.log(`[SUCCESS] Closed #${issue.number} as ${candidate.kind}`);
        }
        closed++;
        break;
      }
    } catch (error) {
      console.error(`[ERROR] Failed to process #${issue.number}: ${error}`);
    }
  }

  console.log(`[INFO] Done: ${closed} issue(s) ${dryRun ? "would be " : ""}closed`);
}

if (import.meta.main) {
  autoCloseIssues().catch(console.error);
}
