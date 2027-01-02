// Excubitor の data-export の入口。Node 版と一緒に実体が無くなったので、理由を出して止まる。
// cernere-admin export-data はあるが、pg_dump / pg_restore 17 を動かす場所が決まっていない (spec/setup/site-data-transfer.md)。
console.error("[site-data-export] not available from Excubitor yet; see spec/setup/site-data-transfer.md");
process.exit(1);
