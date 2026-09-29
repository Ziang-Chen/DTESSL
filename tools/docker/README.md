# Isolated verification

Run from the DTESSL repository (never a parent workspace containing private
papers or other projects):

```sh
docker build -t dtessl-test:v0.4.9 -f tools/docker/Dockerfile tools/docker
docker run --name dtessl-v049-test --network none --cpus 4 --memory 8g \
  --mount type=bind,src="$PWD",dst=/source,readonly \
  --mount type=volume,src=dtessl-v049-build,dst=/build \
  dtessl-test:v0.4.9
```

Keep the container/build volume until its logs have been collected. Use a new
name for another independent run. Do not reuse or delete another task's container.
The Dockerfile contains no source or draft documents in its build context.
