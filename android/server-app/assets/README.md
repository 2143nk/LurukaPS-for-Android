Place the server runtime bundle here as `server_bundle.zip` before building.

Expected archive layout:

```
node
libs/
server/
  package.json
  src/main.js
  node_modules/
  ...
```

The bundle is not tracked in Git (it contains a Node runtime and compiled native
modules). The control app unpacks it into its private `filesDir` on first start.
