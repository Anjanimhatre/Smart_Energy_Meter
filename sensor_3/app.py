# app.py
from flask import Flask, request, jsonify, render_template, send_from_directory
import joblib
import numpy as np
import os

app = Flask(__name__)

# load model + scaler
model = joblib.load("bill_model.pkl")
scaler = joblib.load("scaler.pkl")
FEATURES = ['avg_voltage','avg_current','avg_power','usage_hours_per_day','load_motor_ratio','tariff']

@app.route("/")
def home():
    return "<h2>Smart Energy Meter Server Running ✅</h2><a href='/predict'>Go To Bill Prediction UI</a>"

@app.route("/predict", methods=["GET", "POST"])
def predict():
    # UI page opened from navbar button
    if request.method == "GET":
        return render_template("predict.html")  # ✅ UI for browser users

    # ESP32 sends POST JSON request
    if request.method == "POST":
        data = request.get_json(force=True)
        try:
            x = np.array([[ data[f] for f in FEATURES ]], dtype=float)
        except Exception as e:
            return jsonify({"error": "bad input, required fields: " + ",".join(FEATURES), "detail": str(e)}), 400

        x_s = scaler.transform(x)
        pred = model.predict(x_s)[0]

        # energy consumption calculation
        energy_kwh = float(data['avg_power']) * float(data['usage_hours_per_day']) * 30.0 / 1000.0

        return jsonify({
            "predicted_monthly_bill": float(pred),
            "estimated_monthly_energy_kWh": energy_kwh
        })

# Serve static files (CSS/JS)
@app.route('/static/<path:filename>')
def serve_static(filename):
    return send_from_directory(os.path.join(app.root_path, 'static'), filename)

if __name__ == "__main__":
    app.run(host="0.0.0.0", port=5000)
