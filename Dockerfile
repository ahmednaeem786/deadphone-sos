FROM python:3.12-slim

ENV PYTHONUNBUFFERED=1 \
    TZ=Asia/Kuala_Lumpur

RUN apt-get update && apt-get install -y --no-install-recommends git tzdata \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

# Clone GoogleFindMyTools (with FCM base64 padding fix)
RUN mkdir -p vendor keys \
    && git clone --depth 1 --branch fix/fcm-b64-padding \
       https://github.com/ahmednaeem786/GoogleFindMyTools.git vendor/GoogleFindMyTools

# Install Python dependencies
COPY cloud-watcher/requirements.txt cloud-watcher/requirements.txt
RUN pip install --no-cache-dir --upgrade pip \
    && pip install --no-cache-dir -r cloud-watcher/requirements.txt \
    && pip install --no-cache-dir -r vendor/GoogleFindMyTools/requirements.txt

# Copy watcher code (secrets are injected at runtime via Render Environment Variables)
COPY cloud-watcher/ cloud-watcher/

CMD ["python", "-u", "cloud-watcher/google_watcher.py"]
