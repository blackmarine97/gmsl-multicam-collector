FROM python:3.12-slim

WORKDIR /app
COPY openapi.yaml status_server.py mqtt_control.py ./

ENV STATUS_HOST=0.0.0.0 \
    STATUS_PORT=8080 \
    STATUS_DATA_DIR=/data \
    PYTHONUNBUFFERED=1

RUN useradd --system --uid 10001 app && mkdir -p /data && chown app /data
USER app
VOLUME ["/data"]
EXPOSE 8080

HEALTHCHECK --interval=10s --timeout=3s --retries=3 \
    CMD python -c "import urllib.request,sys; sys.exit(0 if urllib.request.urlopen('http://127.0.0.1:8080/health',timeout=2).status==200 else 1)"

CMD ["python", "status_server.py"]
