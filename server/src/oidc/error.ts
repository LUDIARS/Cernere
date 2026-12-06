/** OAuth errors intentionally expose only protocol-safe descriptions. */
export class OidcError extends Error {
  constructor(
    public readonly error: string,
    public readonly description: string,
    public readonly httpStatus = 400,
  ) {
    super(description);
    this.name = "OidcError";
  }
}
