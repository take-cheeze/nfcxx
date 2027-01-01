require("fs").readFile("/nonexistent/x", (e) => { console.log("cb", e.code); });
