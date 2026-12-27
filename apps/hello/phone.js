// Runs inside the iPhone app while Hello World is open on the X4.
x4.onOpen(function () {
  x4.log("Hello World opened on the X4");
});

x4.onClose(function () {
  x4.log("Hello World closed");
});

x4.onMessage(function (data) {
  if (!data || data.ask !== "hello") return;
  var count = (x4.storage.get("asked") || 0) + 1;
  x4.storage.set("asked", count);
  var time = new Date().toTimeString().slice(0, 5);
  x4.fetch("https://letsencrypt.org/robots.txt", { method: "GET" }, function (status, text, error) {
    var online = error ? "offline" : "online";
    x4.send({ text: "Hello #" + count + " at " + time + ", " + online });
  });
});
