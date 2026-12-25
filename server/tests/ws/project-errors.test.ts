import { describe, expect, it } from "vitest";
import { AppError } from "../../src/error.js";
import { classifyProjectFailure, publicProjectCommandError } from "../../src/ws/project-errors.js";

describe("project command public errors", () => {
  it("never reflects a Voluptas survey answer from an internal error", () => {
    const canary = "private-answer-canary";
    const message = publicProjectCommandError(
      "voluptas_survey",
      new Error(`database rejected ${canary}`),
    );

    expect(message).toBe("Voluptas survey command failed");
    expect(message).not.toContain(canary);
  });

  it("keeps the existing message contract for unrelated project modules", () => {
    expect(publicProjectCommandError("profile", new Error("missing user")))
      .toBe("missing user");
  });

  it("does not reflect the text of a database error", () => {
    const error = Object.assign(new Error("detail from the database"), { code: "23505" });
    expect(publicProjectCommandError("profile", error)).toBe("Project command failed");
  });
});

describe("project command failure kinds", () => {
  it("tells an unknown command, a refusal and an outage apart", () => {
    const outage = Object.assign(new Error("detail"), { code: "57P01" });
    expect(classifyProjectFailure(outage)).toEqual({ code: "unavailable", retryable: true });
    expect(classifyProjectFailure(AppError.withCode(400, "unknown_command", "x"))).toEqual({ code: "unknown_command", retryable: false });
    expect(classifyProjectFailure(AppError.forbidden("x"))).toEqual({ code: "forbidden", retryable: false });
    expect(classifyProjectFailure(AppError.serviceUnavailable("x"))).toEqual({ code: "unavailable", retryable: true });
    expect(classifyProjectFailure(new AppError(429, "x"))).toEqual({ code: "rate_limited", retryable: true });
    expect(classifyProjectFailure(new AppError(418, "x"))).toEqual({ code: "internal", retryable: false });
    expect(classifyProjectFailure(new Error("x"))).toEqual({ code: "internal", retryable: false });
  });
});
