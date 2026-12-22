#!/usr/bin/env bun

// Closes issues that a bot flagged for closing, once nobody has objected for 3 days:
//
// - Duplicates: the dedupe bot's "Found N possible duplicate(s)" comment (scripts/comment-on-duplicates.sh).
//   The issue is closed as a duplicate of the first issue the comment names.
// - Issues orcamon could not reproduce: open issues labelled bot_cant_reproduce, whose not-reproduced
//   comment carries orcamon's hidden mark. The label and the mark are defined in orcamon's
//   orcamon/labels.py (github.com/OrcaSlicer/orcamon), which must change together with this script.
//   The issue is closed as not planned.
//
// An issue stays open when its author reacted 👎 to the bot's latest such comment, or a person (not a bot)
// commented after it. Other bots' comments don't count: orcamon and the dedupe bot both comment on new
// issues, in either order.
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
  user: { type: string; id: number };
}

interface GitHubReaction {
  user: { id: number };
  content: string;
}

const WAIT_DAYS = 3;
const NOT_REPRODUCED_LABEL = "bot_cant_reproduce";
const NOT_REPRODUCED_MARK = "<!-- orcamon:not_reproduced -->";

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

function isNotReproducedComment(comment: GitHubComment): boolean {
  return comment.user.type === "Bot" && comment.body.includes(NOT_REPRODUCED_MARK);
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
  const reactions: GitHubReaction[] = await githubRequest(
    `/repos/${owner}/${repo}/issues/comments/${flagged.id}/reactions?per_page=100`,
    token
  );
  if (reactions.some(r => r.user.id === issue.user.id && r.content === "-1")) {
    return "the author reacted 👎";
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

const NOT_REPRODUCED_CLOSING_COMMENT = `This issue has been automatically closed because orcamon could not reproduce it on the nightly build, and nobody asked to keep it open within ${WAIT_DAYS} days.

If it still happens on the latest nightly, comment here with a project file or the steps that show it, and a maintainer can reopen it.

🤖 OrcaSlicer bot`;

async function autoCloseIssues(): Promise<void> {
  const token = process.env.GITHUB_TOKEN;
  if (!token) {
    throw new Error("GITHUB_TOKEN environment variable is required");
  }
  const owner = process.env.GITHUB_REPOSITORY_OWNER || "OrcaSlicer";
  const repo = process.env.GITHUB_REPOSITORY_NAME || "OrcaSlicer";
  const dryRun = process.env.DRY_RUN === "true";
  console.log(`[INFO] Repository: ${owner}/${repo}${dryRun ? " (dry run: nothing is changed)" : ""}`);

  const cutoff = new Date();
  cutoff.setDate(cutoff.getDate() - WAIT_DAYS);

  // A bot's comment is at least as old as its issue, so only issues older than the wait can be due.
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
      const candidates: { kind: string; flagged: GitHubComment; close: () => Promise<void> }[] = [];

      const dupe = comments.filter(isDuplicateComment).at(-1);
      const duplicateOf = dupe && extractDuplicateIssueNumber(dupe.body);
      if (dupe && duplicateOf) {
        candidates.push({
          kind: `duplicate of #${duplicateOf}`,
          flagged: dupe,
          close: () => closeIssue(owner, repo, issue.number,
            { state_reason: 'duplicate', labels: ['duplicate'] }, duplicateClosingComment(duplicateOf), token),
        });
      }

      const notReproduced = issue.labels.some(l => l.name === NOT_REPRODUCED_LABEL)
        ? comments.filter(isNotReproducedComment).at(-1)
        : undefined;
      if (notReproduced) {
        candidates.push({
          kind: "not reproduced by orcamon",
          flagged: notReproduced,
          close: () => closeIssue(owner, repo, issue.number,
            { state_reason: 'not_planned' }, NOT_REPRODUCED_CLOSING_COMMENT, token),
        });
      }

      // Duplicates first: being a duplicate says more than not being reproduced.
      for (const candidate of candidates) {
        if (new Date(candidate.flagged.created_at) > cutoff) continue;
        const why = await objection(owner, repo, issue, candidate.flagged, comments, token);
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

autoCloseIssues().catch(console.error);

// Make it a module
export {};
